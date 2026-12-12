/*
 * BFpilot - Packages section. See packages.h. Written for BFpilot (MIT).
 *
 * The scan follows BFpilot's filesystem rules: lstat only, no symlinks, no
 * crossing into another mounted filesystem, bounded depth and counts, and it
 * stops at the first fatal I/O error on a root.
 */
#include "packages.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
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
#include "search.h"
#include "titles.h"
#include "title_id.h"
#include "version_compare.h"

#define FOLDERS_PATH BFPILOT_DATA_DIR "/pkg-folders.json"
#define SCAN_DIRS_MAX 20000
#define SCAN_ENTRIES_MAX 200000

typedef struct {
  char path[1024];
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
  volatile int cancel;
  int64_t scanned_at;
  int truncated;
  int errors;
  char note[160];
} cache = {.lock = PTHREAD_MUTEX_INITIALIZER};

/* Work area for the saved folder list; folders_lock guards it. */
static pthread_mutex_t folders_lock = PTHREAD_MUTEX_INITIALIZER;
static char folders[BFPILOT_PACKAGES_FOLDERS_MAX + 1][512];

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
    if(!jl_string(&d, n, folders[*count], 512) && folders[*count][0] == '/') (*count)++;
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

static int fatal_errno(int e) { return e == EIO || e == ESTALE || e == EBADF || e == EFAULT; }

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

/* Returns -1 to stop this root (fatal I/O). */
static int walk(scan_t *s, const char *dir, dev_t dev, int depth, int recursive) {
  if(cache.cancel) return -1;
  if(++s->dirs > SCAN_DIRS_MAX) { s->truncated = 1; return -1; }
  DIR *d = opendir(dir);
  if(!d) { if(fatal_errno(errno)) { s->errors++; return -1; } return 0; }
  struct dirent *e;
  int rc = 0;
  char path[1024];
  for(;;) {
    errno = 0;
    e = readdir(d);
    if(!e) { if(errno && fatal_errno(errno)) { s->errors++; rc = -1; } break; }
    if(++s->entries > SCAN_ENTRIES_MAX) { s->truncated = 1; rc = -1; break; }
    if(e->d_name[0] == '.') continue;
    if(snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) >= (int)sizeof(path)) continue;
    struct stat st;
    if(lstat(path, &st)) { if(fatal_errno(errno)) { s->errors++; rc = -1; break; } continue; }
    /* Another drive mounted here is scanned through its own folder. */
    if(S_ISLNK(st.st_mode) || st.st_dev != dev) continue;
    if(S_ISREG(st.st_mode) && has_pkg_ext(e->d_name)) add_pkg(s, path, &st);
    else if(S_ISDIR(st.st_mode) && recursive && depth < BFPILOT_PACKAGES_DEPTH) {
      if(walk(s, path, dev, depth + 1, 1) < 0) { rc = -1; break; }
    }
    if(cache.cancel || s->truncated) { rc = -1; break; }
  }
  closedir(d);
  return rc;
}

static void scan_root(scan_t *s, const char *root, int recursive) {
  struct stat st;
  if(lstat(root, &st) || !S_ISDIR(st.st_mode)) return;
  walk(s, root, st.st_dev, 0, recursive);
}

static void fill_details(pkg_item_t *it) {
  bfpilot_pkg_details_t *d = calloc(1, sizeof(*d));
  snprintf(it->state, sizeof(it->state), "unknown");
  snprintf(it->kind, sizeof(it->kind), "app");
  if(!d) return;
  if(bfpilot_pkg_parse_details(it->path, d) == 0) {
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
  if(!bfpilot_title_id_valid(it->title_id)) return;
  bfpilot_title_info_t info;
  bfpilot_title_lookup(it->title_id, &info);
  snprintf(it->installed_version, sizeof(it->installed_version), "%s", info.version);
  if(!info.installed) { snprintf(it->state, sizeof(it->state), "not_installed"); return; }
  if(!strcmp(it->kind, "addon")) {
    /* Add-on folders are named by the content label (after the second '-'). */
    const char *label = strrchr(it->content_id, '-');
    char path[256];
    int found = 0;
    for(int i = 0; label && i < BFPILOT_TITLE_BASES && !found; i++) {
      snprintf(path, sizeof(path), "%s/addcont/%s/%s", bfpilot_title_bases[i], it->title_id, label + 1);
      struct stat st;
      found = !lstat(path, &st) && S_ISDIR(st.st_mode);
    }
    snprintf(it->state, sizeof(it->state), "%s", found ? "same" : "not_installed");
    return;
  }
  if(!it->version[0] || !info.version[0]) return; /* unknown */
  int c = bfpilot_version_compare(it->version, info.version);
  snprintf(it->state, sizeof(it->state), "%s", c > 0 ? "older" : c == 0 ? "same" : "newer");
}

static void *scan_thread(void *arg) {
  (void)arg;
  scan_t s = {0};
  char root[64];
  int64_t started = ex_now();
  /* Drives: the root itself (not recursive) and <root>/pkg (recursive). */
  for(int i = 0; i < 8 && !cache.cancel; i++) {
    snprintf(root, sizeof(root), "/mnt/usb%d", i);
    scan_root(&s, root, 0);
    snprintf(root, sizeof(root), "/mnt/usb%d/pkg", i);
    scan_root(&s, root, 1);
  }
  static const char *const others[] = {"/mnt/ext0", "/mnt/ext1", "/mnt/disc"};
  for(int i = 0; i < 3 && !cache.cancel; i++) {
    scan_root(&s, others[i], 0);
    snprintf(root, sizeof(root), "%s/pkg", others[i]);
    scan_root(&s, root, 1);
  }
  scan_root(&s, "/data/pkg", 1);
  /* A copy, so the folder list stays usable during a long scan. */
  int fc = 0;
  char (*extra)[512] = NULL;
  pthread_mutex_lock(&folders_lock);
  if(folders_load(&fc)) s.errors++;
  if(fc && (extra = malloc((size_t)fc * sizeof(*extra)))) memcpy(extra, folders, (size_t)fc * sizeof(*extra));
  pthread_mutex_unlock(&folders_lock);
  for(int i = 0; extra && i < fc && !cache.cancel; i++) scan_root(&s, extra[i], 1);
  free(extra);
  /* PKGs the search index already knows about elsewhere (no index is
   * built for this). Each is checked again: regular file, no symlink. */
  char **indexed = NULL;
  size_t ic = cache.cancel ? 0 : bfpilot_search_pkg_paths(&indexed, BFPILOT_PACKAGES_MAX);
  for(size_t i = 0; i < ic; i++) {
    struct stat st;
    if(!cache.cancel && !s.truncated && !installed_or_system(indexed[i]) &&
       !lstat(indexed[i], &st) && S_ISREG(st.st_mode))
      add_pkg(&s, indexed[i], &st);
    free(indexed[i]);
  }
  free(indexed);
  for(int i = 0; i < s.count && !cache.cancel; i++) fill_details(&s.items[i]);
  bfpilot_log("packages: scan found %d (dirs %d, errors %d, %llds)", s.count, s.dirs, s.errors,
              (long long)(ex_now() - started));
  pthread_mutex_lock(&cache.lock);
  if(cache.cancel) {
    free(s.items);
    snprintf(cache.note, sizeof(cache.note), "Scan cancelled");
  } else {
    free(cache.items);
    cache.items = s.items;
    cache.count = s.count;
    cache.truncated = s.truncated;
    cache.errors = s.errors;
    cache.scanned_at = ex_now();
    snprintf(cache.note, sizeof(cache.note), "%s", s.truncated ? "Stopped early: too many folders or packages" :
             s.errors ? "Some drives could not be read" : "");
  }
  cache.scanning = 0;
  cache.cancel = 0;
  pthread_mutex_unlock(&cache.lock);
  return NULL;
}

static int start_scan(void) {
  pthread_mutex_lock(&cache.lock);
  if(cache.scanning) { pthread_mutex_unlock(&cache.lock); return 0; }
  cache.scanning = 1;
  cache.cancel = 0;
  pthread_mutex_unlock(&cache.lock);
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&attr, 512 * 1024); /* recursion depth is bounded */
  pthread_t t;
  int rc = pthread_create(&t, &attr, scan_thread, NULL);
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
  pthread_mutex_lock(&cache.lock);
  int need = refresh || (!cache.scanned_at && !cache.scanning);
  pthread_mutex_unlock(&cache.lock);
  if(need && start_scan()) return ex_send_error(req, 500, "Could not start the scan");
  jw_buf b = {0};
  pthread_mutex_lock(&cache.lock);
  jw_fmt(&b, "{\"ok\":true,\"scanning\":%s,\"scanned_at\":%lld,\"truncated\":%s,\"errors\":%d,\"note\":",
         cache.scanning ? "true" : "false", (long long)cache.scanned_at, cache.truncated ? "true" : "false", cache.errors);
  jw_str(&b, cache.note);
  jw_raw(&b, ",\"packages\":[");
  for(int i = 0; i < cache.count; i++) {
    const pkg_item_t *it = &cache.items[i];
    jw_raw(&b, i ? ",{" : "{");
    int f = 1;
    jw_key(&b, &f, "path"); jw_str(&b, it->path);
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
    size_t n = strlen(path);
    while(n > 1 && path[n - 1] == '/') path[--n] = 0;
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
