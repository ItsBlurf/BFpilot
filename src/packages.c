/*
 * BFpilot - Packages section. See packages.h. Written for BFpilot (MIT).
 *
 * The scan follows BFpilot's filesystem rules: lstat only, no symlinks, no
 * crossing into another mounted filesystem, bounded depth and counts, and it
 * stops the entire scan at the first fatal drive error.
 */
#include "packages.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include "fs_errors.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "diag.h"
#include "extras_util.h"
#include "paths.h"
#include "pkg_file.h"
#include "net_records.h"
#include "remote_io.h"
#include "search.h"
#include "smb.h"
#include "titles.h"
#include "title_id.h"
#include "version_compare.h"

#define FOLDERS_PATH BFPILOT_DATA_DIR "/pkg-folders.json"
#define SCAN_DIRS_MAX 20000
#define SCAN_ENTRIES_MAX 200000
#define NET_DEPTH 3
#define NET_DIRS_MAX 2000
#define NET_PLACES_MAX 64

typedef struct {
  char path[1024];
  char place[160];      /* name of the network connection, or empty */
  uint64_t size;
  int64_t mtime;
  char title[160], title_id[16], content_id[64], version[32], category[32], platform[8];
  int has_icon;
  char state[16];       /* not_installed older same newer unknown */
  char installed_version[32];
  char kind[8];         /* app patch addon */
} pkg_item_t;

static struct {
  pthread_mutex_t lock;
  pkg_item_t *items;
  int count;
  int scanning;
  int network; /* the running scan looks at network connections */
  atomic_int cancel;
  int forget; /* free the list when the cancelled scan ends */
  int64_t scanned_at;
  int truncated;
  int errors;
  char note[160];
} cache = {.lock = PTHREAD_MUTEX_INITIALIZER};

/* Work area for the saved folder list; folders_lock guards it. */
static pthread_mutex_t folders_lock = PTHREAD_MUTEX_INITIALIZER;
static char folders[BFPILOT_PACKAGES_FOLDERS_MAX + 1][512];

static void normalize_folder(char *path) {
  if(path[0] != '/') return;
  char *out = path, *in = path;
  while(*in) {
    while(*in == '/') in++;
    size_t n = strcspn(in, "/");
    if(n && !(n == 1 && *in == '.')) {
      *out++ = '/';
      memmove(out, in, n);
      out += n;
    }
    in += n;
  }
  if(out == path) *out++ = '/';
  *out = 0;
}

static int folders_load(int *count) {
  *count = 0;
  char *text = NULL;
  size_t size = 0;
  int rc = ex_read_file(FOLDERS_PATH, 64 * 1024, &text, &size);
  if(rc == -ENOENT) return 0;
  if(rc) return rc;
  jl_doc d;
  rc = jl_parse(&d, text, size, 256) ? -EINVAL : 0;
  const jl_node *list = rc ? NULL : jl_get(&d, jl_root(&d), "folders");
  for(const jl_node *n = jl_first(&d, list); n && *count < BFPILOT_PACKAGES_FOLDERS_MAX; n = jl_next(&d, n))
    if(!jl_string(&d, n, folders[*count], 512) && folders[*count][0] == '/') {
      normalize_folder(folders[*count]);
      int i = 0;
      while(i < *count && strcmp(folders[i], folders[*count])) i++;
      if(i == *count) (*count)++;
    }
  jl_free(&d);
  free(text);
  return rc;
}

static int folders_save(int count) {
  jw_buf b = {0};
  jw_raw(&b, "{\"folders\":[");
  for(int i = 0; i < count; i++) { if(i) jw_raw(&b, ","); jw_str(&b, folders[i]); }
  jw_raw(&b, "]}");
  int rc = ex_write_json_atomic(FOLDERS_PATH, &b);
  jw_free(&b);
  return rc;
}

/* ---- scan ---- */

typedef struct {
  pkg_item_t *items;
  int count, cap;
  int dirs;
  int entries; /* looked at, accepted or not */
  int errors;
  int truncated;
  int fatal;
} scan_t;

static int has_pkg_ext(const char *name) {
  size_t n = strlen(name);
  return n > 4 && !strcasecmp(name + n - 4, ".pkg");
}

/* Installed games keep their content as app.pkg files under the title
 * folders; those are not packages to install. System mounts are skipped too. */
static int installed_or_system(const char *path) {
  static const char *const prefixes[] = {"/user/", "/mnt/ext0/user/", "/mnt/ext1/user/", "/system",
                                         "/preinst", "/mnt/sandbox/", "/mnt/pfs/", "/mnt/rnps", NULL};
  for(int i = 0; prefixes[i]; i++)
    if(!strncmp(path, prefixes[i], strlen(prefixes[i]))) return 1;
  return 0;
}

static int stop_on_error(scan_t *s, int error) {
  if(!bfpilot_fs_fatal(error)) return 0;
  s->fatal = error;
  s->errors++;
  return 1;
}

static void add_pkg(scan_t *s, const char *path, const struct stat *st) {
  for(int i = 0; i < s->count; i++) if(!strcmp(s->items[i].path, path)) return;
  if(s->count >= BFPILOT_PACKAGES_MAX) { s->truncated = 1; return; }
  if(s->count == s->cap) {
    int cap = s->cap ? s->cap * 2 : 64;
    pkg_item_t *n = realloc(s->items, (size_t)cap * sizeof(*n));
    if(!n) { s->truncated = 1; return; }
    s->items = n;
    s->cap = cap;
  }
  pkg_item_t *it = &s->items[s->count++];
  memset(it, 0, sizeof(*it));
  snprintf(it->path, sizeof(it->path), "%s", path);
  it->size = (uint64_t)st->st_size;
  it->mtime = (int64_t)st->st_mtime;
}

/* Propagate a stop up the walk. A fatal error also stops later roots. */
static int walk(scan_t *s, const char *dir, dev_t dev, int depth, int recursive) {
  if(cache.cancel) return -1;
  if(++s->dirs > SCAN_DIRS_MAX) { s->truncated = 1; return -1; }
  DIR *d = bfpilot_open_dir(dir, &dev);
  if(!d) return stop_on_error(s, errno) ? -1 : 0;
  struct dirent *e;
  int rc = 0;
  char path[1024];
  for(;;) {
    errno = 0;
    e = readdir(d);
    if(!e) { if(stop_on_error(s, errno)) rc = -1; break; }
    if(++s->entries > SCAN_ENTRIES_MAX) { s->truncated = 1; rc = -1; break; }
    if(e->d_name[0] == '.') continue;
    if(snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) >= (int)sizeof(path)) continue;
    struct stat st;
    if(lstat(path, &st)) { if(stop_on_error(s, errno)) { rc = -1; break; } continue; }
    /* Another drive mounted here is scanned through its own folder. */
    if(S_ISLNK(st.st_mode) || st.st_dev != dev) continue;
    if(S_ISREG(st.st_mode) && has_pkg_ext(e->d_name)) add_pkg(s, path, &st);
    else if(S_ISDIR(st.st_mode) && recursive && depth < BFPILOT_PACKAGES_DEPTH) {
      if(walk(s, path, dev, depth + 1, 1) < 0) { rc = -1; break; }
    }
    if(cache.cancel || s->truncated) { rc = -1; break; }
  }
  if(closedir(d) && stop_on_error(s, errno)) rc = -1;
  return rc;
}

static void scan_root(scan_t *s, const char *root, int recursive) {
  struct stat st;
  if(cache.cancel || s->fatal || s->truncated) return;
  if(lstat(root, &st)) { stop_on_error(s, errno); return; }
  if(!S_ISDIR(st.st_mode)) return;
  walk(s, root, st.st_dev, 0, recursive);
}

/* ---- network connections, only when asked for ---- */

typedef struct {
  char root[64];
  char label[128];
  int shares; /* an SMB server: its shares come first */
} net_place_t;

typedef struct {
  net_place_t items[NET_PLACES_MAX];
  int count;
} net_places_t;

static void add_place(net_places_t *places, const char *prefix, const char *id, const char *label, int shares) {
  if(places->count == NET_PLACES_MAX) return;
  net_place_t *p = &places->items[places->count++];
  snprintf(p->root, sizeof(p->root), "%s%s", prefix, id);
  snprintf(p->label, sizeof(p->label), "%s", label);
  p->shares = shares;
}

static int add_smb_place(const bfpilot_smb_record_t *r, void *context) {
  add_place(context, "/smb/", r->id, r->label[0] ? r->label : r->server, 1);
  return 0;
}

#ifdef BFPILOT_ENABLE_NET_READ
static int add_net_place(const bfpilot_net_record_t *r, int has_password, void *context) {
  (void)has_password;
  add_place(context, "/net/", r->id, r->label[0] ? r->label : r->server, 0);
  return 0;
}
#endif

typedef struct {
  char (*names)[256];
  int count;
} net_names_t;

static int keep_name(net_names_t *names, const char *name) {
  char (*n)[256] = realloc(names->names, (size_t)(names->count + 1) * sizeof(*n));
  if(!n) return -ENOMEM;
  names->names = n;
  snprintf(n[names->count++], sizeof(*n), "%s", name);
  return 0;
}

static int keep_share(const bfpilot_smb_entry_t *e, void *context) {
  size_t n = strlen(e->name);
  /* Shares ending in $ are for administration. */
  if(!e->directory || !n || n > 255 || e->name[n - 1] == '$') return 0;
  return keep_name(context, e->name);
}

/* Depth 0 is the connection itself: its packages and its pkg folder. */
static int net_walk(scan_t *s, bfpilot_io_t *io, const char *dir, const char *label, int depth) {
  if(cache.cancel) return -ECANCELED;
  if(++s->dirs > NET_DIRS_MAX) { s->truncated = 1; return -E2BIG; }
  bfpilot_io_dir_t *d = NULL;
  int rc = bfpilot_io_opendir(io, dir, &d);
  if(rc) return rc;
  net_names_t folders_here = {0};
  char name[1024], path[1024]; /* 255 characters can take 765 bytes */
  struct stat st;
  while(!cache.cancel && !s->truncated && (rc = bfpilot_io_readdir(d, name, sizeof(name), &st)) > 0) {
    rc = 0;
    if(++s->entries > SCAN_ENTRIES_MAX) { s->truncated = 1; break; }
    if(name[0] == '.' || snprintf(path, sizeof(path), "%s/%s", dir, name) >= (int)sizeof(path)) continue;
    if(S_ISREG(st.st_mode) && has_pkg_ext(name)) {
      int before = s->count;
      add_pkg(s, path, &st);
      if(s->count > before) snprintf(s->items[before].place, sizeof(s->items[before].place), "%s", label);
    } else if(S_ISDIR(st.st_mode) && (depth ? depth <= NET_DEPTH : !strcasecmp(name, "pkg"))) {
      if((rc = keep_name(&folders_here, name))) break;
    }
  }
  int closed = bfpilot_io_closedir(d);
  if(!rc) rc = closed;
  for(int i = 0; !rc && i < folders_here.count && !cache.cancel && !s->truncated; i++) {
    snprintf(path, sizeof(path), "%s/%s", dir, folders_here.names[i]);
    rc = net_walk(s, io, path, label, depth + 1);
    /* One folder without access does not hide the others. */
    if(rc == -EACCES || rc == -EPERM || rc == -ENOENT) rc = 0;
  }
  free(folders_here.names);
  return rc;
}

static int net_scan_folder(scan_t *s, const char *root, const char *label) {
  bfpilot_io_t *io = NULL;
  int rc = bfpilot_io_endpoint(root, &io);
  if(!rc) rc = net_walk(s, io, root, label, 0);
  bfpilot_io_end(io);
  return rc;
}

/* Returns the number of connections looked at, and names the failed ones. */
static int scan_network(scan_t *s, char *failed, size_t failed_size) {
  net_places_t *places = calloc(1, sizeof(*places));
  if(!places) return 0;
  if(bfpilot_smb_records(add_smb_place, places)) s->errors++;
#ifdef BFPILOT_ENABLE_NET_READ
  if(bfpilot_net_records(add_net_place, places)) s->errors++;
#endif
  int count = places->count;
  for(int i = 0; i < count && !cache.cancel && !s->truncated; i++) {
    net_place_t *p = &places->items[i];
    int rc = 0;
    if(!p->shares) rc = net_scan_folder(s, p->root, p->label);
    else {
      net_names_t shares = {0};
      rc = bfpilot_smb_list(p->root, keep_share, &shares);
      for(int j = 0; !rc && j < shares.count && !cache.cancel && !s->truncated; j++) {
        char root[400], label[160];
        snprintf(root, sizeof(root), "%s/%s", p->root, shares.names[j]);
        snprintf(label, sizeof(label), "%s", p->label);
        int one = net_scan_folder(s, root, label);
        /* A share this user may not open is normal on a NAS. */
        if(one && one != -EACCES && one != -EPERM && one != -ENOENT) rc = one;
      }
      free(shares.names);
    }
    if(rc && !cache.cancel && !s->truncated) {
      s->errors++;
      bfpilot_log("packages: network connection %s failed rc=%d", p->root, rc);
      size_t used = strlen(failed);
      if(used + strlen(p->label) + 3 < failed_size)
        snprintf(failed + used, failed_size - used, "%s%s", used ? ", " : "", p->label);
    }
  }
  free(places);
  return count;
}

/* Report local I/O errors separately from unreachable network shares. */
static int fill_details(pkg_item_t *it) {
  bfpilot_pkg_details_t *d = calloc(1, sizeof(*d));
  snprintf(it->state, sizeof(it->state), "unknown");
  snprintf(it->kind, sizeof(it->kind), "app");
  if(!d) return 0;
  int rc = bfpilot_pkg_parse_details(it->path, d);
  if(rc && it->place[0]) rc = -1;
  if(!rc) {
    snprintf(it->title, sizeof(it->title), "%s", d->title_name);
    snprintf(it->title_id, sizeof(it->title_id), "%s", d->title_id);
    snprintf(it->content_id, sizeof(it->content_id), "%s", d->content_id);
    snprintf(it->version, sizeof(it->version), "%s", d->app_ver);
    snprintf(it->category, sizeof(it->category), "%s", d->category);
    snprintf(it->platform, sizeof(it->platform), "%s", d->platform);
    it->has_icon = d->has_icon;
    /* PS4 categories: gp = patch, ac = add-on. */
    if(!strcasecmp(d->category, "gp")) snprintf(it->kind, sizeof(it->kind), "patch");
    else if(!strcasecmp(d->category, "ac") || d->content_type == 0x1B) snprintf(it->kind, sizeof(it->kind), "addon");
  }
  free(d);
  if(!bfpilot_title_id_valid(it->title_id)) return rc;
  bfpilot_title_info_t info;
  int lookup = bfpilot_title_lookup(it->title_id, &info);
  if(lookup) return lookup;
  snprintf(it->installed_version, sizeof(it->installed_version), "%s", info.version);
  if(!info.installed) { snprintf(it->state, sizeof(it->state), "not_installed"); return rc; }
  if(!strcmp(it->kind, "addon")) {
    /* Add-on folders are named by the content label (after the second '-'). */
    const char *label = strrchr(it->content_id, '-');
    char path[256];
    int found = 0;
    for(int i = 0; label && i < BFPILOT_TITLE_BASES && !found; i++) {
      snprintf(path, sizeof(path), "%s/addcont/%s/%s", bfpilot_title_bases[i], it->title_id, label + 1);
      struct stat st;
      if(lstat(path, &st)) {
        if(bfpilot_fs_fatal(errno)) return -errno;
      } else found = S_ISDIR(st.st_mode);
    }
    snprintf(it->state, sizeof(it->state), "%s", found ? "same" : "not_installed");
    return rc;
  }
  if(!it->version[0] || !info.version[0]) return rc; /* unknown */
  int c = bfpilot_version_compare(it->version, info.version);
  snprintf(it->state, sizeof(it->state), "%s", c > 0 ? "older" : c == 0 ? "same" : "newer");
  return rc;
}

/* A server that stops answering costs one wait, not one for every package. */
static void fill_all_details(scan_t *s) {
  char silent[64] = "";
  for(int i = 0; i < s->count && !cache.cancel; i++) {
    pkg_item_t *it = &s->items[i];
    size_t root = 0;
    if(it->place[0])
      for(int slashes = 0; it->path[root] && (it->path[root] != '/' || ++slashes < 3); root++) {}
    if(root && strlen(silent) == root && !strncmp(it->path, silent, root)) {
      snprintf(it->state, sizeof(it->state), "unknown");
      snprintf(it->kind, sizeof(it->kind), "app");
      continue;
    }
    int64_t started = ex_now();
    int rc = fill_details(it);
    if(stop_on_error(s, -rc)) break;
    if(rc && root && root < sizeof(silent) && ex_now() - started >= 8) {
      snprintf(silent, sizeof(silent), "%.*s", (int)root, it->path);
      s->errors++;
      bfpilot_log("packages: %s stopped answering, its package details are skipped", silent);
    }
  }
}

static void scan_drives(scan_t *scan) {
  char root[64];
  /* Drives: the root itself (not recursive) and <root>/pkg (recursive). */
  for(int i = 0; i < 8 && !cache.cancel; i++) {
    snprintf(root, sizeof(root), "/mnt/usb%d", i);
    scan_root(scan, root, 0);
    snprintf(root, sizeof(root), "/mnt/usb%d/pkg", i);
    scan_root(scan, root, 1);
  }
  static const char *const others[] = {"/mnt/ext0", "/mnt/ext1", "/mnt/disc"};
  for(int i = 0; i < 3 && !cache.cancel; i++) {
    scan_root(scan, others[i], 0);
    snprintf(root, sizeof(root), "%s/pkg", others[i]);
    scan_root(scan, root, 1);
  }
  scan_root(scan, "/data/pkg", 1);
  if(cache.cancel || scan->fatal || scan->truncated) return;
  /* A copy, so the folder list stays usable during a long scan. */
  int fc = 0;
  char (*extra)[512] = NULL;
  pthread_mutex_lock(&folders_lock);
  int rc = folders_load(&fc);
  if(rc && !stop_on_error(scan, -rc)) scan->errors++;
  if(fc && (extra = malloc((size_t)fc * sizeof(*extra)))) memcpy(extra, folders, (size_t)fc * sizeof(*extra));
  pthread_mutex_unlock(&folders_lock);
  for(int i = 0; extra && i < fc && !cache.cancel; i++) scan_root(scan, extra[i], 1);
  free(extra);
  /* PKGs the search index already knows about elsewhere (no index is
   * built for this). Each is checked again: regular file, no symlink. */
  char **indexed = NULL;
  if(cache.cancel || scan->fatal || scan->truncated) return;
  size_t ic = bfpilot_search_pkg_paths(&indexed, BFPILOT_PACKAGES_MAX);
  for(size_t i = 0; i < ic; i++) {
    struct stat st;
    if(!cache.cancel && !scan->fatal && !scan->truncated && !installed_or_system(indexed[i])) {
      if(lstat(indexed[i], &st)) stop_on_error(scan, errno);
      else if(S_ISREG(st.st_mode)) add_pkg(scan, indexed[i], &st);
    }
    free(indexed[i]);
  }
  free(indexed);
}

/* Caller holds cache.lock. */
static void forget_list(void) {
  free(cache.items);
  cache.items = NULL;
  cache.count = cache.truncated = cache.errors = cache.forget = 0;
  cache.scanned_at = 0;
  cache.note[0] = 0;
}

void bfpilot_packages_forget(void) {
  pthread_mutex_lock(&cache.lock);
  if(cache.scanning) cache.cancel = cache.forget = 1;
  else forget_list();
  pthread_mutex_unlock(&cache.lock);
}

static void *scan_thread(void *arg) {
  int network = arg != NULL;
  scan_t s = {0};
  char failed[96] = "";
  int64_t started = ex_now();
  if(network) (void)scan_network(&s, failed, sizeof(failed));
  else scan_drives(&s);
  if(!s.fatal) fill_all_details(&s);
  bfpilot_log("packages: %s scan found %d (dirs %d, errors %d, %llds)", network ? "network" : "drive", s.count, s.dirs, s.errors,
              (long long)(ex_now() - started));
  pthread_mutex_lock(&cache.lock);
  if(cache.cancel || s.fatal) {
    free(s.items);
    if(s.fatal) cache.errors = s.errors;
    snprintf(cache.note, sizeof(cache.note), "%s", s.fatal ?
             "Scan stopped. Check the drive. The previous list is unchanged." : "Scan cancelled");
  } else {
    /* The other kind of scan keeps its results. */
    int found = s.count;
    pkg_item_t *all = realloc(s.items, (size_t)(found + cache.count + 1) * sizeof(*all));
    if(all) {
      s.items = all;
      for(int i = 0; i < cache.count; i++)
        if((cache.items[i].place[0] != 0) != network) all[s.count++] = cache.items[i];
    }
    free(cache.items);
    cache.items = s.items;
    cache.count = s.count;
    cache.truncated = s.truncated;
    cache.errors = s.errors;
    cache.scanned_at = ex_now();
    if(failed[0]) snprintf(cache.note, sizeof(cache.note), "Could not read: %s", failed);
    else snprintf(cache.note, sizeof(cache.note), "%s", s.truncated ? "Stopped early: too many folders or packages" :
             s.errors ? "Some drives could not be read" : "");
  }
  if(cache.forget) forget_list();
  cache.scanning = 0;
  cache.cancel = 0;
  pthread_mutex_unlock(&cache.lock);
  return NULL;
}

static int start_scan(int network, int refresh) {
  pthread_mutex_lock(&cache.lock);
  /* Polling must not restart a cancelled or failed first scan. Decide while
   * holding the lock so another poll cannot launch a second scan. */
  if(cache.scanning || (!refresh && (cache.scanned_at || cache.errors || cache.note[0]))) {
    pthread_mutex_unlock(&cache.lock);
    return network ? -EBUSY : 0;
  }
  cache.scanning = 1;
  cache.network = network;
  cache.cancel = 0;
  pthread_mutex_unlock(&cache.lock);
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&attr, 512 * 1024); /* recursion depth is bounded */
  pthread_t t;
  int rc = pthread_create(&t, &attr, scan_thread, network ? &cache : NULL);
  pthread_attr_destroy(&attr);
  if(rc) {
    pthread_mutex_lock(&cache.lock);
    cache.scanning = 0;
    pthread_mutex_unlock(&cache.lock);
    return -rc;
  }
  return 0;
}

static int list_request(const http_request_t *req) {
  int refresh = ex_arg_int(req, "refresh", 0) != 0;
  if(start_scan(0, refresh)) return ex_send_error(req, 500, "Could not start the scan");
  jw_buf b = {0};
  pthread_mutex_lock(&cache.lock);
  jw_fmt(&b, "{\"ok\":true,\"scanning\":%s,\"network\":%s,\"scanned_at\":%lld,\"truncated\":%s,\"errors\":%d,\"note\":",
         cache.scanning ? "true" : "false", cache.scanning && cache.network ? "true" : "false", (long long)cache.scanned_at, cache.truncated ? "true" : "false", cache.errors);
  jw_str(&b, cache.note);
  jw_raw(&b, ",\"packages\":[");
  for(int i = 0; i < cache.count; i++) {
    const pkg_item_t *it = &cache.items[i];
    jw_raw(&b, i ? ",{" : "{");
    int f = 1;
    jw_key(&b, &f, "path"); jw_str(&b, it->path);
    if(it->place[0]) { jw_key(&b, &f, "place"); jw_str(&b, it->place); }
    jw_key(&b, &f, "size"); jw_fmt(&b, "%llu", (unsigned long long)it->size);
    jw_key(&b, &f, "mtime"); jw_fmt(&b, "%lld", (long long)it->mtime);
    jw_key(&b, &f, "title"); jw_str(&b, it->title);
    jw_key(&b, &f, "title_id"); jw_str(&b, it->title_id);
    jw_key(&b, &f, "content_id"); jw_str(&b, it->content_id);
    jw_key(&b, &f, "version"); jw_str(&b, it->version);
    jw_key(&b, &f, "category"); jw_str(&b, it->category);
    jw_key(&b, &f, "platform"); jw_str(&b, it->platform);
    jw_key(&b, &f, "kind"); jw_str(&b, it->kind);
    jw_key(&b, &f, "has_icon"); jw_raw(&b, it->has_icon ? "true" : "false");
    jw_key(&b, &f, "state"); jw_str(&b, it->state);
    jw_key(&b, &f, "installed_version"); jw_str(&b, it->installed_version);
    jw_raw(&b, "}");
  }
  jw_raw(&b, "]}");
  pthread_mutex_unlock(&cache.lock);
  return ex_send_json(req, 200, &b);
}

static int folders_request(const http_request_t *req) {
  pthread_mutex_lock(&folders_lock);
  int count = 0, rc = folders_load(&count), status = 200;
  const char *msg = "";
  if(!ex_is_post(req) && strcmp(req->path, "/api/packages/folders")) { status = 404; msg = "not found"; }
  else if(rc) { status = 500; msg = "The folder list is unreadable; the file was left as is"; }
  else if(ex_is_post(req)) {
    char path[512];
    ex_arg(req, "path", path, sizeof(path));
    normalize_folder(path);
    size_t n = strlen(path);
    int found = -1;
    for(int i = 0; i < count; i++) if(!strcmp(folders[i], path)) found = i;
    struct stat st;
    if(!ex_action_ok(req)) { status = 403; msg = "Needs a confirmed request"; }
    else if(!strcmp(req->path, "/api/packages/folders/add")) {
      if(path[0] != '/' || strstr(path, "/../") || (n >= 3 && !strcmp(path + n - 3, "/.."))) { status = 400; msg = "Choose a folder"; }
      else if(lstat(path, &st) || !S_ISDIR(st.st_mode)) { status = 404; msg = "That folder does not exist"; }
      else if(found >= 0) { status = 409; msg = "Already added"; }
      else if(count >= BFPILOT_PACKAGES_FOLDERS_MAX) { status = 409; msg = "The list is full"; }
      else { snprintf(folders[count++], 512, "%s", path); if(folders_save(count)) { status = 500; msg = "Could not save"; } }
    } else if(!strcmp(req->path, "/api/packages/folders/remove")) {
      if(found < 0) { status = 404; msg = "Not in the list"; }
      else {
        memmove(folders[found], folders[found + 1], 512 * (size_t)(count - found - 1));
        count--;
        if(folders_save(count)) { status = 500; msg = "Could not save"; }
      }
    } else { status = 404; msg = "not found"; }
  }
  jw_buf b = {0};
  if(status == 200) {
    jw_raw(&b, "{\"ok\":true,\"folders\":[");
    for(int i = 0; i < count; i++) { if(i) jw_raw(&b, ","); jw_str(&b, folders[i]); }
    jw_raw(&b, "]}");
  }
  pthread_mutex_unlock(&folders_lock);
  if(status != 200) return ex_send_error(req, status, msg);
  return ex_send_json(req, 200, &b);
}

int bfpilot_packages_route(const http_request_t *req, int *handled) {
  *handled = 1;
  const char *p = req->path;
  if(!strcmp(p, "/api/packages/list")) return list_request(req);
  if(!strncmp(p, "/api/packages/folders", 21)) return folders_request(req);
  if(ex_is_post(req) && !strcmp(p, "/api/packages/scan-network")) {
    if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
    net_places_t *places = calloc(1, sizeof(*places));
    if(!places) return ex_send_error(req, 500, "Out of memory");
    (void)bfpilot_smb_records(add_smb_place, places);
#ifdef BFPILOT_ENABLE_NET_READ
    (void)bfpilot_net_records(add_net_place, places);
#endif
    int count = places->count;
    free(places);
    if(!count) return ex_send_error(req, 409, "No network connection is saved. Add one in Files first.");
    int rc = start_scan(1, 1);
    if(rc == -EBUSY) return ex_send_error(req, 409, "A scan is already running");
    if(rc) return ex_send_error(req, 500, "Could not start the scan");
    return ex_send_ok(req, "Scanning network connections");
  }
  if(ex_is_post(req) && !strcmp(p, "/api/packages/cancel")) {
    if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
    pthread_mutex_lock(&cache.lock);
    if(cache.scanning) cache.cancel = 1;
    pthread_mutex_unlock(&cache.lock);
    return ex_send_ok(req, "Cancelling");
  }
  *handled = 0;
  return 0;
}
