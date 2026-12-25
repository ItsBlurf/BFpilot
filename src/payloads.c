/*
 * BFpilot - Payloads section. See payloads.h.
 *
 * The GitHub part is a port of the GitHub direct-download Hub written by
 * ItsBlurf for Payload Manager+ (src/github_hub.c; same author, relicensed
 * here under BFpilot's MIT license): repository list with defaults, release
 * cache with a one-hour lifetime and stale fallback, payload-only assets,
 * GitHub's published SHA-256 digests and API asset downloads.
 * The catalog follows the public payloads_v2.json format (see
 * payload_catalog.h). Everything else is written for BFpilot.
 *
 * Pictures: a downloaded payload keeps one in .meta/NAME.icon. A GitHub
 * project's picture is the icon a catalog shows for it (PLK's mirror names the
 * project in "source"), else an icon file in the repository, else its owner's
 * profile picture.
 */
#include "payloads.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app_settings.h"
#include "diag.h"
#include "extras_util.h"
#include "fs_errors.h"
#include "payload_catalog.h"
#include "payload_launch.h"
#include "paths.h"

#ifdef BFPILOT_ENABLE_HTTPS
#include "https_fetch.h"
#endif

#define META_DIR BFPILOT_PAYLOAD_DIR "/.meta"
#define STATE_PATH BFPILOT_DATA_DIR "/payloads.json"
#define REPOS_PATH BFPILOT_DATA_DIR "/github-repos.json"
#define CATALOGS_PATH BFPILOT_DATA_DIR "/catalogs.json"
#define CACHE_DIR BFPILOT_DATA_DIR "/cache"
#define LIBRARY_MAX_ENTRIES 2000
#define PAYLOAD_MAX_BYTES (512ull << 20)
#define GH_CACHE_TTL_SEC 3600
#define CATALOG_TTL_SEC (24 * 3600)
#define GH_MAX_REPOS 40
#define GH_MAX_RELEASES 20
#define CATALOG_MAX_SOURCES 16
#define DEFAULT_CATALOG_URL "https://itsplk.github.io/ps5-payloads-mirror/payloads_v2.json"
#define DEFAULT_CATALOG_NAME "PLK payload mirror"

static pthread_mutex_t cfg_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---------------------------------------------------------------- helpers */

static void lib_path(char *out, size_t size, const char *name) {
  snprintf(out, size, "%s/%s", BFPILOT_PAYLOAD_DIR, name);
}

static void meta_path(char *out, size_t size, const char *name) {
  snprintf(out, size, "%s/%s.json", META_DIR, name);
}

static void icon_path(char *out, size_t size, const char *name) {
  snprintf(out, size, "%s/%s.icon", META_DIR, name);
}

#ifdef BFPILOT_ENABLE_HTTPS
static uint64_t fnv1a(const char *s) {
  uint64_t h = 1469598103934665603ull;
  for(; *s; s++) { h ^= (unsigned char)*s; h *= 1099511628211ull; }
  return h;
}
#endif

static int file_size(const char *path, uint64_t *size, int64_t *mtime) {
  struct stat st;
  if(lstat(path, &st)) return -errno;
  if(!S_ISREG(st.st_mode)) return -EINVAL;
  if(size) *size = (uint64_t)st.st_size;
  if(mtime) *mtime = (int64_t)st.st_mtime;
  return 0;
}

/* Sidecar metadata: where a library file came from. */
typedef struct {
  char source[16];   /* github | catalog | import */
  char repo[128], tag[96], asset[EX_NAME_CAP];
  char catalog_url[1024], catalog_id[96], catalog_name[128];
  char version[96];
  char sha256[65];
  char origin[1024]; /* imported from */
  long long added_at;
} payload_meta_t;

static int meta_load(const char *name, payload_meta_t *m) {
  memset(m, 0, sizeof(*m));
  char path[1024], *text = NULL;
  size_t size = 0;
  meta_path(path, sizeof(path), name);
  int rc = ex_read_file(path, 64 * 1024, &text, &size);
  if(rc) return rc;
  jl_doc d;
  rc = jl_parse(&d, text, size, 200) ? -EINVAL : 0;
  if(!rc) {
    const jl_node *r = jl_root(&d);
    jl_get_string(&d, r, "source", m->source, sizeof(m->source));
    jl_get_string(&d, r, "repo", m->repo, sizeof(m->repo));
    jl_get_string(&d, r, "tag", m->tag, sizeof(m->tag));
    jl_get_string(&d, r, "asset", m->asset, sizeof(m->asset));
    jl_get_string(&d, r, "catalog_url", m->catalog_url, sizeof(m->catalog_url));
    jl_get_string(&d, r, "catalog_id", m->catalog_id, sizeof(m->catalog_id));
    jl_get_string(&d, r, "catalog_name", m->catalog_name, sizeof(m->catalog_name));
    jl_get_string(&d, r, "version", m->version, sizeof(m->version));
    jl_get_string(&d, r, "sha256", m->sha256, sizeof(m->sha256));
    jl_get_string(&d, r, "origin", m->origin, sizeof(m->origin));
    m->added_at = jl_get_int64(&d, r, "added_at", 0);
  }
  jl_free(&d);
  free(text);
  return rc;
}

static void meta_json(jw_buf *b, const payload_meta_t *m) {
  int first = 1;
  jw_raw(b, "{");
  jw_key(b, &first, "source"); jw_str(b, m->source);
  jw_key(b, &first, "repo"); jw_str(b, m->repo);
  jw_key(b, &first, "tag"); jw_str(b, m->tag);
  jw_key(b, &first, "asset"); jw_str(b, m->asset);
  jw_key(b, &first, "catalog_url"); jw_str(b, m->catalog_url);
  jw_key(b, &first, "catalog_id"); jw_str(b, m->catalog_id);
  jw_key(b, &first, "catalog_name"); jw_str(b, m->catalog_name);
  jw_key(b, &first, "version"); jw_str(b, m->version);
  jw_key(b, &first, "sha256"); jw_str(b, m->sha256);
  jw_key(b, &first, "origin"); jw_str(b, m->origin);
  jw_key(b, &first, "added_at"); jw_fmt(b, "%lld", m->added_at);
  jw_raw(b, "}");
}

/* Favorites: {"favorites":["a.elf",...]} */
#define FAV_MAX 256
typedef struct { char names[FAV_MAX][EX_NAME_CAP]; int count; } favorites_t;

static void favorites_load(favorites_t *f) {
  memset(f, 0, sizeof(*f));
  char *text = NULL;
  size_t size = 0;
  if(ex_read_file(STATE_PATH, 256 * 1024, &text, &size)) return;
  jl_doc d;
  if(!jl_parse(&d, text, size, 4096)) {
    const jl_node *list = jl_get(&d, jl_root(&d), "favorites");
    for(const jl_node *n = jl_first(&d, list); n && f->count < FAV_MAX; n = jl_next(&d, n))
      if(!jl_string(&d, n, f->names[f->count], sizeof(f->names[0])) && ex_payload_name(f->names[f->count]))
        f->count++;
  }
  jl_free(&d);
  free(text);
}

static int favorites_save(const favorites_t *f) {
  jw_buf b = {0};
  jw_raw(&b, "{\"favorites\":[");
  for(int i = 0; i < f->count; i++) { if(i) jw_raw(&b, ","); jw_str(&b, f->names[i]); }
  jw_raw(&b, "]}");
  int rc = ex_write_json_atomic(STATE_PATH, &b);
  jw_free(&b);
  return rc;
}

static int favorite_index(const favorites_t *f, const char *name) {
  for(int i = 0; i < f->count; i++) if(!strcmp(f->names[i], name)) return i;
  return -1;
}

/* Remember exactly what the user agreed to replace. A new or edited file
 * must survive even if it appears while we are downloading or importing. */
static int target_snapshot(const char *path, struct stat *st) {
  if(!lstat(path, st)) return S_ISREG(st->st_mode) ? 0 : -EINVAL;
  if(errno != ENOENT) return -errno;
  memset(st, 0, sizeof(*st));
  return 0;
}

static int target_unchanged(const char *path, const struct stat *old) {
  struct stat now;
  int rc = target_snapshot(path, &now);
  if(rc) return rc;
  return now.st_mode == old->st_mode && now.st_dev == old->st_dev && now.st_ino == old->st_ino &&
         now.st_size == old->st_size && now.st_mtim.tv_sec == old->st_mtim.tv_sec &&
         now.st_mtim.tv_nsec == old->st_mtim.tv_nsec && now.st_ctim.tv_sec == old->st_ctim.tv_sec &&
         now.st_ctim.tv_nsec == old->st_ctim.tv_nsec ? 0 : -EAGAIN;
}

/* Pick the final library name for an incoming file.
 * mode: "" or "ask" -> -EEXIST on clash; "replace"; "keep" -> "name (2).elf". */
static int choose_name(const char *wanted, const char *mode, char *out, size_t size, struct stat *before) {
  if(!ex_payload_name(wanted) || strlen(wanted) >= size) return -EINVAL;
  char path[1024];
  lib_path(path, sizeof(path), wanted);
  int rc = target_snapshot(path, before);
  if(rc) return rc;
  if(!before->st_mode || !strcmp(mode, "replace")) {
    snprintf(out, size, "%s", wanted);
    return 0;
  }
  if(strcmp(mode, "keep")) return -EEXIST;
  const char *dot = strrchr(wanted, '.');
  for(int i = 2; i < 100; i++) {
    if(snprintf(out, size, "%.*s (%d)%s", (int)(dot - wanted), wanted, i, dot) >= (int)size)
      return -ENAMETOOLONG;
    lib_path(path, sizeof(path), out);
    rc = target_snapshot(path, before);
    if(rc || !before->st_mode) return rc;
  }
  return -EEXIST;
}

#define DETAILS_FAILED 1 /* payload saved, details could not be installed */

/* Move a finished temporary file into the library and write its metadata. */
/* The details are written completely before the payload is replaced, so a full
 * disk changes nothing. */
static int commit_file(const char *tmp, const char *final_name, const struct stat *before, payload_meta_t *meta) {
  char path[1024], details[1024], staged[1100];
  lib_path(path, sizeof(path), final_name);
  meta_path(details, sizeof(details), final_name);
  snprintf(staged, sizeof(staged), "%s.new", details);
  int rc = ex_mkdirs(META_DIR);
  if(rc) return rc;
  struct stat details_before;
  rc = target_snapshot(details, &details_before);
  if(rc) return rc;
  int fd = open(tmp, O_RDONLY | O_NOFOLLOW);
  if(fd < 0) return -errno;
  if(fsync(fd)) rc = -errno;
  close(fd);
  if(rc) return rc;
  meta->added_at = ex_now();
  jw_buf b = {0};
  meta_json(&b, meta);
  rc = ex_write_json_atomic(staged, &b);
  jw_free(&b);
  if(rc) return rc;
  rc = target_unchanged(path, before);
  if(!rc) rc = target_unchanged(details, &details_before);
  if(!rc && rename(tmp, path)) rc = -errno;
  if(rc) { unlink(staged); return rc; }
  icon_path(details, sizeof(details), final_name);
  (void)unlink(details); /* the old picture belongs to the replaced file */
  meta_path(details, sizeof(details), final_name);
  if(rename(staged, details)) {
    /* The payload is in place; old details would describe the wrong file. */
    bfpilot_log("payloads: details of %s could not be replaced (%d)", final_name, errno);
    unlink(staged);
    unlink(details);
    return DETAILS_FAILED;
  }
  return 0;
}

/* ---------------------------------------------------------------- library */

static int library_request(const http_request_t *req) {
  if(ex_mkdirs(BFPILOT_PAYLOAD_DIR)) return ex_send_error(req, 500, "Cannot create the payload folder");
  DIR *dir = bfpilot_open_dir(BFPILOT_PAYLOAD_DIR, NULL);
  if(!dir) return ex_send_error(req, 500, "Cannot read the payload folder");
  pthread_mutex_lock(&cfg_lock);
  favorites_t *fav = calloc(1, sizeof(*fav));
  if(fav) favorites_load(fav);
  pthread_mutex_unlock(&cfg_lock);
  jw_buf b = {0};
  jw_raw(&b, "{\"ok\":true,\"folder\":");
  jw_str(&b, BFPILOT_PAYLOAD_DIR);
  jw_raw(&b, ",\"payloads\":[");
  int first = 1, count = 0, rc = 0;
  while(1) {
    errno = 0;
    struct dirent *e = readdir(dir);
    if(!e) { rc = -errno; break; }
    if(++count > LIBRARY_MAX_ENTRIES + 3) { rc = -E2BIG; break; }
    if(!ex_payload_name(e->d_name)) continue;
    char path[1024];
    uint64_t size;
    int64_t mtime;
    lib_path(path, sizeof(path), e->d_name);
    int err = file_size(path, &size, &mtime);
    if(bfpilot_fs_fatal(-err)) { rc = err; break; }
    if(err) continue;
    payload_meta_t m;
    err = meta_load(e->d_name, &m);
    if(bfpilot_fs_fatal(-err)) { rc = err; break; }
    if(err) snprintf(m.source, sizeof(m.source), "import");
    if(!first) jw_raw(&b, ",");
    first = 0;
    jw_raw(&b, "{\"name\":");
    jw_str(&b, e->d_name);
    int picture = 0;
#ifdef BFPILOT_ENABLE_HTTPS
    char icon[1024];
    struct stat icon_st;
    icon_path(icon, sizeof(icon), e->d_name);
    picture = !strcmp(m.source, "catalog") || !strcmp(m.source, "github");
    if(!picture) {
      if(!lstat(icon, &icon_st)) picture = S_ISREG(icon_st.st_mode);
      else if(bfpilot_fs_fatal(errno)) { rc = -errno; break; }
    }
#endif
    jw_fmt(&b, ",\"size\":%llu,\"mtime\":%lld,\"favorite\":%s,\"icon\":%s,\"meta\":", (unsigned long long)size,
           (long long)mtime, fav && favorite_index(fav, e->d_name) >= 0 ? "true" : "false", picture ? "true" : "false");
    meta_json(&b, &m);
    jw_raw(&b, "}");
  }
  closedir(dir);
  free(fav);
  if(rc) {
    jw_free(&b);
    return ex_send_error(req, 500, rc == -E2BIG ? "Too many files in the payload folder" : "Cannot read the payload folder");
  }
#ifdef BFPILOT_ENABLE_HTTPS
  jw_raw(&b, "],\"https\":true}");
#else
  jw_raw(&b, "],\"https\":false}");
#endif
  return ex_send_json(req, 200, &b);
}

static int copy_into(const char *src, int dst_fd, uint64_t *copied) {
  int fd = open(src, O_RDONLY | O_NOFOLLOW);
  if(fd < 0) return -errno;
  char *buf = malloc(1 << 16);
  int rc = buf ? 0 : -ENOMEM;
  *copied = 0;
  while(!rc) {
    ssize_t n = read(fd, buf, 1 << 16);
    if(n < 0 && errno == EINTR) continue;
    if(n < 0) { rc = -errno; break; }
    if(!n) break;
    for(ssize_t done = 0; done < n;) {
      ssize_t w = write(dst_fd, buf + done, (size_t)(n - done));
      if(w < 0 && errno == EINTR) continue;
      if(w <= 0) { rc = w < 0 ? -errno : -EIO; break; }
      done += w;
    }
    *copied += (uint64_t)n;
    if(*copied > PAYLOAD_MAX_BYTES) rc = -EFBIG;
  }
  free(buf);
  close(fd);
  return rc;
}

/* Temporary files of a download or import that never ended, for example because
 * the console was switched off. The caller is the only one using the prefix. */
static void remove_leftovers(const char *prefix) {
  DIR *d = opendir(BFPILOT_PAYLOAD_DIR);
  if(!d) return;
  struct dirent *e;
  while((e = readdir(d))) {
    char path[1024];
    if(strncmp(e->d_name, prefix, strlen(prefix))) continue;
    if(snprintf(path, sizeof(path), "%s/%s", BFPILOT_PAYLOAD_DIR, e->d_name) < (int)sizeof(path)) (void)unlink(path);
  }
  closedir(d);
}

static int import_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Import needs a confirmed request");
  char src[1024], mode[16];
  if(!ex_arg(req, "path", src, sizeof(src)) || src[0] != '/') return ex_send_error(req, 400, "Choose a file to add");
  ex_arg(req, "mode", mode, sizeof(mode));
  const char *base = strrchr(src, '/') + 1;
  if(!ex_payload_name(base)) return ex_send_error(req, 400, "Only .elf, .bin and .js files can be added");
  if(!strncmp(src, BFPILOT_PAYLOAD_DIR "/", strlen(BFPILOT_PAYLOAD_DIR) + 1))
    return ex_send_error(req, 409, "That file is already in the payload library");
  struct stat source;
  int rc = target_snapshot(src, &source);
  if(rc || !source.st_mode) return ex_send_error(req, 404, "The file is missing or is not a regular file");
  uint64_t size = (uint64_t)source.st_size;
  if(size == 0 || size > PAYLOAD_MAX_BYTES) return ex_send_error(req, 413, "Payloads must be 1 byte to 512 MiB");
  if(ex_mkdirs(META_DIR)) return ex_send_error(req, 500, "Cannot create the payload folder");
  pthread_mutex_lock(&cfg_lock);
  char final_name[EX_NAME_CAP];
  struct stat before;
  rc = choose_name(base, mode, final_name, sizeof(final_name), &before);
  if(rc == -ENAMETOOLONG) {
    pthread_mutex_unlock(&cfg_lock);
    return ex_send_error(req, 400, "The name is too long for a numbered copy");
  }
  if(rc == -EEXIST) {
    pthread_mutex_unlock(&cfg_lock);
    jw_buf b = {0};
    jw_raw(&b, "{\"ok\":false,\"conflict\":true,\"name\":");
    jw_str(&b, base);
    jw_raw(&b, ",\"error\":\"A payload with this name is already in the library\"}");
    return ex_send_json(req, 409, &b);
  }
  if(rc) { pthread_mutex_unlock(&cfg_lock); return ex_send_error(req, 500, "The payload folder could not be read"); }
  char tmp[1024];
  remove_leftovers(".part-import-");
  snprintf(tmp, sizeof(tmp), "%s/.part-import-XXXXXX", BFPILOT_PAYLOAD_DIR);
  int fd = mkstemp(tmp);
  if(fd < 0) { pthread_mutex_unlock(&cfg_lock); return ex_send_error(req, 500, "Cannot write to the payload folder"); }
  uint64_t copied = 0;
  rc = copy_into(src, fd, &copied);
  if(!rc && fsync(fd)) rc = -errno;
  close(fd);
  payload_meta_t m;
  memset(&m, 0, sizeof(m));
  snprintf(m.source, sizeof(m.source), "import");
  snprintf(m.origin, sizeof(m.origin), "%s", src);
#ifdef BFPILOT_ENABLE_HTTPS
  if(!rc) rc = bfpilot_sha256_file(tmp, m.sha256);
#endif
  if(!rc && copied != size) rc = -EAGAIN;
  if(!rc) rc = target_unchanged(src, &source);
  if(!rc) rc = commit_file(tmp, final_name, &before, &m);
  if(rc) unlink(tmp);
  pthread_mutex_unlock(&cfg_lock);
  if(rc == DETAILS_FAILED) return ex_send_error(req, 500, "Payload saved, but its details could not be saved");
  if(rc == -EAGAIN) return ex_send_error(req, 409, "A file changed while adding the payload");
  if(rc) return ex_send_error(req, 500, rc == -ENOSPC ? "Not enough space" : "Could not add the payload");
  bfpilot_log("payloads: imported %s as %s", src, final_name);
  jw_buf b = {0};
  jw_raw(&b, "{\"ok\":true,\"name\":");
  jw_str(&b, final_name);
  jw_raw(&b, ",\"message\":\"Added to Payloads\"}");
  return ex_send_json(req, 200, &b);
}

static int delete_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Delete needs a confirmed request");
  char name[EX_NAME_CAP], path[1024];
  if(!ex_arg(req, "name", name, sizeof(name)) || !ex_payload_name(name)) return ex_send_error(req, 400, "Invalid payload");
  pthread_mutex_lock(&cfg_lock);
  lib_path(path, sizeof(path), name);
  int rc = unlink(path) ? -errno : 0;
  if(rc && rc != -ENOENT) {
    pthread_mutex_unlock(&cfg_lock);
    return ex_send_error(req, 500, "Could not delete the payload; nothing was changed");
  }
  meta_path(path, sizeof(path), name);
  (void)unlink(path);
  icon_path(path, sizeof(path), name);
  (void)unlink(path);
  favorites_t *fav = calloc(1, sizeof(*fav));
  if(fav) {
    favorites_load(fav);
    int i = favorite_index(fav, name);
    if(i >= 0) {
      memmove(fav->names[i], fav->names[i + 1], sizeof(fav->names[0]) * (size_t)(fav->count - i - 1));
      fav->count--;
      favorites_save(fav);
    }
    free(fav);
  }
  pthread_mutex_unlock(&cfg_lock);
  if(rc == -ENOENT) return ex_send_error(req, 404, "That payload is no longer in the library");
  return ex_send_ok(req, "Deleted");
}

static int favorite_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
  char name[EX_NAME_CAP];
  if(!ex_arg(req, "name", name, sizeof(name)) || !ex_payload_name(name)) return ex_send_error(req, 400, "Invalid payload");
  int on = ex_arg_int(req, "on", 1) != 0;
  pthread_mutex_lock(&cfg_lock);
  favorites_t *fav = calloc(1, sizeof(*fav));
  int rc = fav ? 0 : -ENOMEM;
  if(!rc) {
    favorites_load(fav);
    int i = favorite_index(fav, name);
    if(on && i < 0 && fav->count >= FAV_MAX) {
      free(fav);
      pthread_mutex_unlock(&cfg_lock);
      return ex_send_error(req, 409, "The favorites list is full");
    }
    if(on && i < 0) snprintf(fav->names[fav->count++], sizeof(fav->names[0]), "%s", name);
    if(!on && i >= 0) {
      memmove(fav->names[i], fav->names[i + 1], sizeof(fav->names[0]) * (size_t)(fav->count - i - 1));
      fav->count--;
    }
    rc = favorites_save(fav);
    free(fav);
  }
  pthread_mutex_unlock(&cfg_lock);
  return rc ? ex_send_error(req, 500, "Could not save favorites") : ex_send_ok(req, on ? "Added to favorites" : "Removed from favorites");
}

int bfpilot_payloads_exists(const char *name) {
  char path[1024];
  if(!ex_payload_name(name)) return 0;
  lib_path(path, sizeof(path), name);
  return file_size(path, NULL, NULL) == 0;
}

int bfpilot_payloads_launch(const char *name) {
  char path[1024];
  if(!ex_payload_name(name)) return -EINVAL;
  lib_path(path, sizeof(path), name);
  if(file_size(path, NULL, NULL)) return -ENOENT;
  return bfpilot_launch_payload_path(path);
}

static int launch_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Launch needs a confirmed request");
  char name[EX_NAME_CAP];
  if(!ex_arg(req, "name", name, sizeof(name)) || !ex_payload_name(name)) return ex_send_error(req, 400, "Invalid payload");
  int rc = bfpilot_payloads_launch(name);
  if(rc == -ENOENT) return ex_send_error(req, 404, "That payload is no longer in the library");
  if(rc == -ECONNREFUSED) return ex_send_error(req, 503, "The payload loader is not answering on port 9021");
  if(rc) return ex_send_error(req, 500, "The payload could not be sent to the loader");
  return ex_send_ok(req, "Sent to the payload loader");
}

#ifdef BFPILOT_ENABLE_HTTPS
/* ------------------------------------------------------------ download job */

typedef struct {
  char url[1024];
  int policy;
  char accept[64];
  char wanted[EX_NAME_CAP];
  char mode[16];
  char expect_sha[65];
  struct stat before;
  struct stat details_before;
  payload_meta_t meta;
} job_spec_t;

static struct {
  pthread_mutex_t lock;
  int running, saving;
  atomic_int cancel;
  char state[16]; /* idle running done failed cancelled */
  char name[EX_NAME_CAP];
  char message[256];
  uint64_t done, total;
  int64_t started_at, finished_at;
} job = {.lock = PTHREAD_MUTEX_INITIALIZER, .state = "idle"};

static void payload_icon_after_download(const char *name, const payload_meta_t *m);

int bfpilot_payload_download_busy(void) {
  pthread_mutex_lock(&job.lock);
  int running = job.running;
  pthread_mutex_unlock(&job.lock);
  return running;
}

static void job_progress(void *context, uint64_t done, uint64_t total) {
  (void)context;
  pthread_mutex_lock(&job.lock);
  job.done = done;
  job.total = total;
  pthread_mutex_unlock(&job.lock);
}

static void job_finish(const char *state, const char *message, const char *name) {
  pthread_mutex_lock(&job.lock);
  snprintf(job.state, sizeof(job.state), "%s", state);
  snprintf(job.message, sizeof(job.message), "%s", message);
  if(name) snprintf(job.name, sizeof(job.name), "%s", name);
  job.running = 0;
  job.finished_at = ex_now();
  long elapsed_ms = (long)(job.finished_at - job.started_at) * 1000;
  char detail[sizeof(job.message)];
  snprintf(detail, sizeof(detail), "%s", job.message);
  int cancelled = !strcmp(state, "cancelled"), done = !strcmp(state, "done");
  pthread_mutex_unlock(&job.lock);
  if(!cancelled) bfpilot_notify_job(done ? "Payload download finished" : "Payload download failed", detail, elapsed_ms);
}

/* Updates belong to the chosen library entry, even for a numbered copy.
 * An explicit replace from the conflict dialog is a separate operation. */
static int check_update(job_spec_t *s) {
  if(!s->before.st_mode) return -ENOENT;
  char path[1024];
  meta_path(path, sizeof(path), s->wanted);
  int rc = target_snapshot(path, &s->details_before);
  if(rc) return rc;
  payload_meta_t old;
  rc = meta_load(s->wanted, &old);
  if(rc) return rc;
  if(strcmp(old.source, s->meta.source)) return -EINVAL;
  if(!strcmp(old.source, "github"))
    return strcasecmp(old.repo, s->meta.repo) || strcmp(old.asset, s->meta.asset) ? -EINVAL : 0;
  return strcmp(old.catalog_url, s->meta.catalog_url) || strcmp(old.catalog_id, s->meta.catalog_id) ? -EINVAL : 0;
}

static void *job_thread(void *arg) {
  job_spec_t *s = arg;
  char tmp[1024], sha[65] = "", msg[256];
  bfpilot_https_info_t info;
  int rc = ex_mkdirs(META_DIR);
  int fd = -1;
  if(!rc) {
    remove_leftovers(".part-dl-");
    snprintf(tmp, sizeof(tmp), "%s/.part-dl-XXXXXX", BFPILOT_PAYLOAD_DIR);
    fd = mkstemp(tmp);
    if(fd < 0) rc = -errno;
  }
  if(rc) {
    job_finish("failed", "Cannot write to the payload folder", NULL);
    free(s);
    return NULL;
  }
  bfpilot_log("payloads: downloading %s from %s", s->wanted, s->meta.source);
  rc = bfpilot_https_download_fd(s->url, s->policy, fd, PAYLOAD_MAX_BYTES, s->accept[0] ? s->accept : NULL,
                                 &job.cancel, job_progress, NULL, sha, &info);
  if(!rc && fsync(fd)) rc = -errno;
  close(fd);
  if(!rc && info.bytes == 0) { rc = -EIO; snprintf(info.error, sizeof(info.error), "The download was empty"); }
  if(!rc && s->expect_sha[0] && strcasecmp(sha, s->expect_sha)) {
    rc = -EBADMSG;
    snprintf(info.error, sizeof(info.error), "Checksum mismatch: the file was not saved");
  }
  if(rc) {
    unlink(tmp);
    bfpilot_log("payloads: download failed (%d) %s", rc, info.error);
    job_finish(rc == -ECANCELED ? "cancelled" : "failed", rc == -ECANCELED ? "Cancelled" : info.error, NULL);
    free(s);
    return NULL;
  }
  pthread_mutex_lock(&cfg_lock);
  const char *final_name = s->wanted;
  if(!strcmp(s->mode, "update")) {
    char path[1024];
    meta_path(path, sizeof(path), final_name);
    rc = target_unchanged(path, &s->details_before);
  }
  pthread_mutex_lock(&job.lock);
  if(!rc && job.cancel) rc = -ECANCELED;
  if(!rc) job.saving = 1;
  pthread_mutex_unlock(&job.lock);
  if(!rc) {
    snprintf(s->meta.sha256, sizeof(s->meta.sha256), "%s", sha);
    rc = commit_file(tmp, final_name, &s->before, &s->meta);
  }
  pthread_mutex_unlock(&cfg_lock);
  if(rc) {
    unlink(tmp);
    if(rc == -ECANCELED) job_finish("cancelled", "Cancelled", NULL);
    else job_finish("failed", rc == DETAILS_FAILED ? "Payload saved, but its details could not be saved" :
                    rc == -EAGAIN ? "The library changed during the download. Nothing was replaced." :
                    "Could not save the payload", NULL);
  } else {
    snprintf(msg, sizeof(msg), "Saved %s", final_name);
    bfpilot_log("payloads: saved %s (%s)", final_name, sha);
    payload_icon_after_download(final_name, &s->meta);
    job_finish("done", msg, final_name);
  }
  free(s);
  return NULL;
}

/* Starts the job or sends the reason it cannot start. */
static int job_start(const http_request_t *req, job_spec_t *s) {
  int update = !strcmp(s->mode, "update");
  char target[EX_NAME_CAP], final_name[EX_NAME_CAP];
  if(update && (!ex_arg(req, "target", target, sizeof(target)) || !ex_payload_name(target) ||
                !ex_payload_name(s->wanted) || strcasecmp(strrchr(target, '.'), strrchr(s->wanted, '.')))) {
    free(s);
    return ex_send_error(req, 400, "Invalid update target or file type");
  }
  pthread_mutex_lock(&cfg_lock);
  int pick = choose_name(update ? target : s->wanted, update ? "replace" : s->mode,
                         final_name, sizeof(final_name), &s->before);
  if(!pick) {
    snprintf(s->wanted, sizeof(s->wanted), "%s", final_name);
    if(update) pick = check_update(s);
  }
  pthread_mutex_unlock(&cfg_lock);
  if(pick && update) {
    free(s);
    return ex_send_error(req, 409, "The library entry has changed. Check for updates again.");
  }
  if(pick && pick != -EEXIST) {
    free(s);
    if(pick == -ENAMETOOLONG) return ex_send_error(req, 400, "The name is too long for a numbered copy");
    return ex_send_error(req, 500, "Cannot use that payload name");
  }
  if(pick) {
    free(s);
    jw_buf b = {0};
    jw_raw(&b, "{\"ok\":false,\"conflict\":true,\"error\":\"A payload with this name is already in the library\"}");
    return ex_send_json(req, 409, &b);
  }
  pthread_mutex_lock(&job.lock);
  if(job.running) {
    pthread_mutex_unlock(&job.lock);
    free(s);
    return ex_send_error(req, 409, "Another download is running");
  }
  job.running = 1;
  job.started_at = ex_now();
  job.cancel = 0;
  job.saving = 0;
  job.done = job.total = 0;
  snprintf(job.state, sizeof(job.state), "running");
  snprintf(job.name, sizeof(job.name), "%s", s->wanted);
  snprintf(job.message, sizeof(job.message), "Downloading");
  pthread_mutex_unlock(&job.lock);
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&attr, 256 * 1024);
  pthread_t t;
  int rc = pthread_create(&t, &attr, job_thread, s);
  pthread_attr_destroy(&attr);
  if(rc) {
    free(s);
    job_finish("failed", "Could not start the download", NULL);
    return ex_send_error(req, 500, "Could not start the download");
  }
  return ex_send_ok(req, "Download started");
}

static int job_request(const http_request_t *req) {
  jw_buf b = {0};
  pthread_mutex_lock(&job.lock);
  jw_raw(&b, "{\"ok\":true,\"state\":");
  jw_str(&b, job.state);
  jw_raw(&b, ",\"name\":");
  jw_str(&b, job.name);
  jw_raw(&b, ",\"message\":");
  jw_str(&b, job.message);
  jw_fmt(&b, ",\"done\":%llu,\"total\":%llu,\"finished_at\":%lld}", (unsigned long long)job.done,
         (unsigned long long)job.total, (long long)job.finished_at);
  pthread_mutex_unlock(&job.lock);
  return ex_send_json(req, 200, &b);
}

static int job_cancel_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
  pthread_mutex_lock(&job.lock);
  int running = job.running, saving = running && job.saving;
  if(running && !saving) job.cancel = 1;
  pthread_mutex_unlock(&job.lock);
  if(saving) return ex_send_error(req, 409, "Already saving the payload");
  return ex_send_ok(req, running ? "Cancelling" : "No download is running");
}

/* ---------------------------------------------------------- GitHub (Hub) */

static const char DEFAULT_REPO[] = "ItsBlurf/PoorDS4";

static int valid_slug(const char *slug) {
  if(!slug || !slug[0] || strlen(slug) >= 128) return 0;
  const char *slash = strchr(slug, '/');
  if(!slash || slash == slug || !slash[1] || strchr(slash + 1, '/')) return 0;
  for(const char *p = slug; *p; p++)
    if(!(isalnum((unsigned char)*p) || *p == '-' || *p == '_' || *p == '.' || *p == '/')) return 0;
  /* Neither part may be "." or ".." (they would leave the API path). */
  return strncmp(slug, "./", 2) && strncmp(slug, "../", 3) && strcmp(slash + 1, ".") && strcmp(slash + 1, "..");
}

/* "https://github.com/a/b", "a/b.git", " a/b/ " -> "a/b" */
static int normalize_slug(const char *in, char *out, size_t out_size) {
  char tmp[256];
  const char *p = in;
  size_t n = 0;
  if(!in || out_size < 4) return -1;
  while(*p == ' ' || *p == '\t') p++;
  if(!strncasecmp(p, "https://", 8)) p += 8;
  else if(!strncasecmp(p, "http://", 7)) p += 7;
  if(!strncasecmp(p, "github.com/", 11)) p += 11;
  else if(!strncasecmp(p, "www.github.com/", 15)) p += 15;
  while(*p && *p != '?' && *p != '#' && n + 1 < sizeof(tmp)) {
    if(*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') break;
    tmp[n++] = *p++;
  }
  tmp[n] = 0;
  while(n > 0 && tmp[n - 1] == '/') tmp[--n] = 0;
  if(n > 4 && !strcasecmp(tmp + n - 4, ".git")) { tmp[n - 4] = 0; n -= 4; }
  /* Keep only owner/repo from longer GitHub URLs (…/releases/tag/x). */
  char *first = strchr(tmp, '/');
  char *second = first ? strchr(first + 1, '/') : NULL;
  if(second) *second = 0;
  if(!valid_slug(tmp)) return -1;
  snprintf(out, out_size, "%s", tmp);
  return 0;
}

static int is_self_asset(const char *name) { return !strncasecmp(name, "bfpilot", 7); }

typedef struct { char (*repos)[128]; int count; } repo_list_t;

static int repos_load(char repos[][128], int *count) {
  *count = 0;
  char *text = NULL;
  size_t size = 0;
  int rc = ex_read_file(REPOS_PATH, 16 * 1024, &text, &size);
  if(rc == -ENOENT) {
    snprintf(repos[0], 128, "%s", DEFAULT_REPO);
    *count = 1;
    return 0;
  }
  if(rc) return rc;
  jl_doc d;
  rc = jl_parse(&d, text, size, 512) ? -EINVAL : 0;
  const jl_node *list = rc ? NULL : jl_get(&d, jl_root(&d), "repos");
  if(!rc && (!list || list->type != JL_ARRAY)) rc = -EINVAL;
  for(const jl_node *n = jl_first(&d, list); !rc && n && *count < GH_MAX_REPOS; n = jl_next(&d, n)) {
    char slug[128];
    if(jl_string(&d, n, slug, sizeof(slug)) || !valid_slug(slug)) continue;
    int dup = 0;
    for(int i = 0; i < *count; i++) dup |= !strcasecmp(repos[i], slug);
    if(!dup) snprintf(repos[(*count)++], 128, "%s", slug);
  }
  jl_free(&d);
  free(text);
  return rc;
}

static int repos_save(char repos[][128], int count) {
  jw_buf b = {0};
  jw_raw(&b, "{\"repos\":[");
  for(int i = 0; i < count; i++) { if(i) jw_raw(&b, ","); jw_str(&b, repos[i]); }
  jw_raw(&b, "]}");
  int rc = ex_write_json_atomic(REPOS_PATH, &b);
  jw_free(&b);
  return rc;
}

static int repos_request(const http_request_t *req) {
  static char repos[GH_MAX_REPOS][128];
  pthread_mutex_lock(&cfg_lock);
  int count = 0, rc = repos_load(repos, &count);
  int changed = 0;
  char slug[128] = "", input[300], msg[160] = "";
  int status = 200;
  if(!rc && ex_is_post(req)) {
    if(!ex_action_ok(req)) { status = 403; snprintf(msg, sizeof(msg), "Needs a confirmed request"); }
    else if(!strcmp(req->path, "/api/payloads/github/repos/add")) {
      ex_arg(req, "repo", input, sizeof(input));
      if(normalize_slug(input, slug, sizeof(slug))) { status = 400; snprintf(msg, sizeof(msg), "Use owner/repo, for example ItsBlurf/BFpilot"); }
      else {
        int dup = 0;
        for(int i = 0; i < count; i++) dup |= !strcasecmp(repos[i], slug);
        if(dup) { status = 409; snprintf(msg, sizeof(msg), "Already added"); }
        else if(count >= GH_MAX_REPOS) { status = 409; snprintf(msg, sizeof(msg), "The list is full (%d)", GH_MAX_REPOS); }
        else { snprintf(repos[count++], 128, "%s", slug); changed = 1; }
      }
    } else if(!strcmp(req->path, "/api/payloads/github/repos/remove")) {
      ex_arg(req, "repo", input, sizeof(input));
      int found = -1;
      if(!normalize_slug(input, slug, sizeof(slug)))
        for(int i = 0; i < count; i++) if(!strcasecmp(repos[i], slug)) found = i;
      if(found < 0) { status = 404; snprintf(msg, sizeof(msg), "Not in the list"); }
      else {
        memmove(repos[found], repos[found + 1], 128 * (size_t)(count - found - 1));
        count--;
        changed = 1;
      }
    } else { status = 404; snprintf(msg, sizeof(msg), "not found"); }
    if(changed && repos_save(repos, count)) { status = 500; snprintf(msg, sizeof(msg), "Could not save the list"); }
  }
  jw_buf b = {0};
  if(rc) { status = 500; snprintf(msg, sizeof(msg), "The repository list is unreadable; the file was left as is"); }
  if(status == 200) {
    jw_raw(&b, "{\"ok\":true,\"repos\":[");
    for(int i = 0; i < count; i++) { if(i) jw_raw(&b, ","); jw_str(&b, repos[i]); }
    jw_raw(&b, "]}");
  }
  pthread_mutex_unlock(&cfg_lock);
  if(status != 200) { jw_free(&b); return ex_send_error(req, status, msg); }
  return ex_send_json(req, 200, &b);
}

static void gh_cache_path(const char *repo, char *out, size_t size) {
  char safe[160];
  size_t j = 0;
  for(size_t i = 0; repo[i] && j + 1 < sizeof(safe); i++) safe[j++] = repo[i] == '/' ? '_' : repo[i];
  safe[j] = 0;
  snprintf(out, size, "%s/github/%s.json", CACHE_DIR, safe);
}

/* Convert GitHub's releases array into our cache document. */
static int gh_normalize(const char *repo, const char *raw, size_t raw_size, jw_buf *out) {
  jl_doc d;
  if(jl_parse(&d, raw, raw_size, 200000) || jl_root(&d)->type != JL_ARRAY) { jl_free(&d); return -EINVAL; }
  jw_raw(out, "{\"repo\":");
  jw_str(out, repo);
  jw_fmt(out, ",\"fetched_at\":%lld,\"releases\":[", (long long)ex_now());
  int releases = 0;
  char *text = malloc(1200);
  if(!text) { jl_free(&d); return -ENOMEM; }
  for(const jl_node *r = jl_first(&d, jl_root(&d)); r && releases < GH_MAX_RELEASES; r = jl_next(&d, r)) {
    char tag[96];
    if(r->type != JL_OBJECT || jl_get_string(&d, r, "tag_name", tag, sizeof(tag)) || !tag[0]) continue;
    if(jl_get_bool(&d, r, "draft", 0)) continue;
    jw_raw(out, releases++ ? ",{" : "{");
    int first = 1;
    jw_key(out, &first, "tag"); jw_str(out, tag);
    jl_get_string(&d, r, "name", text, 256);
    jw_key(out, &first, "name"); jw_str(out, text[0] ? text : tag);
    jl_get_string(&d, r, "published_at", text, 64);
    jw_key(out, &first, "published_at"); jw_str(out, text);
    jl_get_string(&d, r, "body", text, 1200);
    jw_key(out, &first, "body"); jw_str(out, text);
    jw_key(out, &first, "prerelease"); jw_raw(out, jl_get_bool(&d, r, "prerelease", 0) ? "true" : "false");
    jw_key(out, &first, "assets");
    jw_raw(out, "[");
    int assets = 0;
    const jl_node *list = jl_get(&d, r, "assets");
    for(const jl_node *a = jl_first(&d, list); a && assets < 24; a = jl_next(&d, a)) {
      char name[EX_NAME_CAP], url[1024], api[1024] = "", digest[80] = "", checksum[65] = "";
      if(jl_get_string(&d, a, "name", name, sizeof(name)) || !ex_payload_name(name) || is_self_asset(name)) continue;
      if(jl_get_string(&d, a, "browser_download_url", url, sizeof(url)) ||
         strncmp(url, "https://github.com/", 19)) continue;
      if(jl_get_string(&d, a, "url", api, sizeof(api)) ||
         strncmp(api, "https://api.github.com/repos/", 29)) api[0] = 0;
      /* Missing and null mean GitHub did not provide a checksum. Never
       * silently turn a malformed or truncated digest into an unchecked file. */
      const jl_node *hash = jl_get(&d, a, "digest");
      if(hash && hash->type != JL_NULL) {
        if(jl_string(&d, hash, digest, sizeof(digest)) || strncmp(digest, "sha256:", 7) ||
           !bfpilot_sha256_hex_valid(digest + 7)) continue;
        snprintf(checksum, sizeof(checksum), "%s", digest + 7);
      }
      jw_raw(out, assets++ ? ",{" : "{");
      int f2 = 1;
      jw_key(out, &f2, "name"); jw_str(out, name);
      jw_key(out, &f2, "size"); jw_fmt(out, "%lld", jl_get_int64(&d, a, "size", 0));
      jw_key(out, &f2, "url"); jw_str(out, url);
      jw_key(out, &f2, "api_url"); jw_str(out, api);
      jw_key(out, &f2, "checksum"); jw_str(out, checksum);
      jw_raw(out, "}");
    }
    jw_raw(out, "]}");
  }
  free(text);
  jw_raw(out, "]}");
  jl_free(&d);
  return out->failed ? -ENOMEM : 0;
}

/* Load the cached document for repo, fetching per policy:
 * refresh 0 = cache if any, 1 = always fetch, 2 = fetch when older than the TTL.
 * On a failed fetch an existing cache is kept (stale=1). */
static int gh_releases(const char *repo, int refresh, char **doc, size_t *doc_size, int *stale,
                       char *error, size_t error_size, long long *reset) {
  char path[512];
  gh_cache_path(repo, path, sizeof(path));
  char *cached = NULL;
  size_t cached_size = 0;
  long long fetched_at = 0;
  *stale = 0;
  if(!ex_read_file(path, 4 << 20, &cached, &cached_size)) {
    jl_doc d;
    char check[128] = "";
    if(!jl_parse(&d, cached, cached_size, 200000)) {
      jl_get_string(&d, jl_root(&d), "repo", check, sizeof(check));
      fetched_at = jl_get_int64(&d, jl_root(&d), "fetched_at", 0);
    }
    jl_free(&d);
    if(strcasecmp(check, repo)) { free(cached); cached = NULL; }
  }
  long long age = ex_now() - fetched_at;
  int want = !cached || refresh == 1 || (refresh == 2 && (age < 0 || age >= GH_CACHE_TTL_SEC));
  if(!want) { *doc = cached; *doc_size = cached_size; return 0; }
  char url[256], *raw = NULL;
  size_t raw_size = 0;
  bfpilot_https_info_t info;
  snprintf(url, sizeof(url), "https://api.github.com/repos/%s/releases?per_page=%d", repo, GH_MAX_RELEASES);
  int rc = bfpilot_https_get(url, BFPILOT_HTTPS_GITHUB, 8 << 20, "application/vnd.github+json", &raw, &raw_size, &info);
  jw_buf b = {0};
  if(!rc) rc = gh_normalize(repo, raw, raw_size, &b);
  free(raw);
  if(!rc) {
    (void)ex_mkdirs(CACHE_DIR "/github");
    int saved = ex_write_cache_atomic(path, b.data, b.len);
    free(cached);
    if(saved && refresh) {
      jw_free(&b);
      snprintf(error, error_size, "Cannot save the release list");
      return saved;
    }
    *doc = b.data;
    *doc_size = b.len;
    return 0;
  }
  jw_free(&b);
  snprintf(error, error_size, "%s", info.error[0] ? info.error : "Unexpected answer from GitHub");
  if(reset) *reset = info.ratelimit_reset;
  if(cached) { *stale = 1; *doc = cached; *doc_size = cached_size; return 0; }
  return rc;
}

static int releases_request(const http_request_t *req) {
  char input[300], repo[128], error[192] = "";
  if(!ex_arg(req, "repo", input, sizeof(input)) || normalize_slug(input, repo, sizeof(repo)))
    return ex_send_error(req, 400, "Invalid repository");
  int refresh = (int)ex_arg_int(req, "refresh", 2);
  char *doc = NULL;
  size_t size = 0;
  int stale = 0;
  long long reset = 0;
  int rc = gh_releases(repo, refresh, &doc, &size, &stale, error, sizeof(error), &reset);
  if(rc) {
    jw_buf b = {0};
    jw_raw(&b, "{\"ok\":false,\"error\":");
    jw_str(&b, error[0] ? error : "Could not load releases");
    jw_fmt(&b, ",\"reset\":%lld}", reset);
    return ex_send_json(req, rc == -ENOENT ? 404 : 502, &b);
  }
  jl_doc d;
  jw_buf b = {0};
  if(jl_parse(&d, doc, size, 200000)) { jl_free(&d); free(doc); return ex_send_error(req, 500, "Release cache is damaged"); }
  const jl_node *rels = jl_get(&d, jl_root(&d), "releases");
  long long fetched = jl_get_int64(&d, jl_root(&d), "fetched_at", 0);
  jw_raw(&b, "{\"ok\":true,\"repo\":");
  jw_str(&b, repo);
  jw_fmt(&b, ",\"fetched_at\":%lld,\"stale\":%s,\"reset\":%lld,\"warning\":", fetched, stale ? "true" : "false", reset);
  jw_str(&b, stale ? error : "");
  jw_raw(&b, ",\"releases\":");
  if(rels) jw_rawn(&b, doc + rels->off, rels->len);
  else jw_raw(&b, "[]");
  jw_raw(&b, "}");
  jl_free(&d);
  free(doc);
  return ex_send_json(req, 200, &b);
}

static int github_download_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Download needs a confirmed request");
  char input[300], repo[128], tag[96], asset[EX_NAME_CAP], mode[16], error[192] = "";
  if(!ex_arg(req, "repo", input, sizeof(input)) || normalize_slug(input, repo, sizeof(repo)) ||
     !ex_arg(req, "tag", tag, sizeof(tag)) || !tag[0] || !ex_arg(req, "asset", asset, sizeof(asset)) ||
     !ex_payload_name(asset))
    return ex_send_error(req, 400, "Invalid release asset");
  if(is_self_asset(asset)) return ex_send_error(req, 400, "BFpilot is not added to its own payload library");
  ex_arg(req, "mode", mode, sizeof(mode));
  char *doc = NULL;
  size_t size = 0;
  int stale = 0;
  if(gh_releases(repo, 0, &doc, &size, &stale, error, sizeof(error), NULL))
    return ex_send_error(req, 502, error[0] ? error : "Release data unavailable");
  jl_doc d;
  job_spec_t *s = calloc(1, sizeof(*s));
  int found = 0;
  if(s && !jl_parse(&d, doc, size, 200000)) {
    for(const jl_node *r = jl_first(&d, jl_get(&d, jl_root(&d), "releases")); r && !found; r = jl_next(&d, r)) {
      char t[96];
      if(jl_get_string(&d, r, "tag", t, sizeof(t)) || strcmp(t, tag)) continue;
      for(const jl_node *a = jl_first(&d, jl_get(&d, r, "assets")); a && !found; a = jl_next(&d, a)) {
        char name[EX_NAME_CAP], url[1024], api[1024];
        if(jl_get_string(&d, a, "name", name, sizeof(name)) || strcmp(name, asset)) continue;
        if(jl_get_string(&d, a, "url", url, sizeof(url)) ||
           jl_get_string(&d, a, "checksum", s->expect_sha, sizeof(s->expect_sha)) ||
           (s->expect_sha[0] && !bfpilot_sha256_hex_valid(s->expect_sha))) continue;
        if(jl_get_string(&d, a, "api_url", api, sizeof(api))) api[0] = 0;
        /* Prefer the API asset URL for this exact repository (as the Hub does). */
        char prefix[256];
        snprintf(prefix, sizeof(prefix), "https://api.github.com/repos/%s/releases/assets/", repo);
        size_t pl = strlen(prefix);
        if(!strncasecmp(api, prefix, pl) && api[pl] && strspn(api + pl, "0123456789") == strlen(api + pl)) {
          snprintf(s->url, sizeof(s->url), "%s", api);
          snprintf(s->accept, sizeof(s->accept), "application/octet-stream");
        } else {
          snprintf(s->url, sizeof(s->url), "%s", url);
        }
        found = 1;
      }
    }
  }
  if(s) jl_free(&d);
  free(doc);
  if(!s) return ex_send_error(req, 500, "Out of memory");
  if(!found) { free(s); return ex_send_error(req, 404, "That file is not in the release; refresh the list"); }
  s->policy = BFPILOT_HTTPS_GITHUB;
  snprintf(s->wanted, sizeof(s->wanted), "%s", asset);
  snprintf(s->mode, sizeof(s->mode), "%s", mode);
  snprintf(s->meta.source, sizeof(s->meta.source), "github");
  snprintf(s->meta.repo, sizeof(s->meta.repo), "%s", repo);
  snprintf(s->meta.tag, sizeof(s->meta.tag), "%s", tag);
  snprintf(s->meta.asset, sizeof(s->meta.asset), "%s", asset);
  snprintf(s->meta.version, sizeof(s->meta.version), "%s", tag);
  return job_start(req, s);
}

/* ---------------------------------------------------------------- catalogs */

typedef struct { char name[128]; char url[1024]; } catalog_source_t;

/* Work area for the saved catalog list; cfg_lock guards it. */
static catalog_source_t catalog_list[CATALOG_MAX_SOURCES + 1];

static int sources_load(int *count) {
  *count = 0;
  char *text = NULL;
  size_t size = 0;
  int rc = ex_read_file(CATALOGS_PATH, 64 * 1024, &text, &size);
  if(rc == -ENOENT) {
    snprintf(catalog_list[0].name, sizeof(catalog_list[0].name), DEFAULT_CATALOG_NAME);
    snprintf(catalog_list[0].url, sizeof(catalog_list[0].url), DEFAULT_CATALOG_URL);
    *count = 1;
    return 0;
  }
  if(rc) return rc;
  jl_doc d;
  rc = jl_parse(&d, text, size, 1024) ? -EINVAL : 0;
  const jl_node *arr = rc ? NULL : jl_get(&d, jl_root(&d), "sources");
  for(const jl_node *n = jl_first(&d, arr); n && *count < CATALOG_MAX_SOURCES; n = jl_next(&d, n)) {
    catalog_source_t *s = &catalog_list[*count];
    if(jl_get_string(&d, n, "url", s->url, sizeof(s->url)) || !bfpilot_https_url_allowed(s->url, BFPILOT_HTTPS_ANY)) continue;
    jl_get_string(&d, n, "name", s->name, sizeof(s->name));
    if(!s->name[0]) {
      size_t host = strnlen(s->url + 8, sizeof(s->name) - 1);
      memcpy(s->name, s->url + 8, host);
      s->name[host] = 0;
    }
    (*count)++;
  }
  jl_free(&d);
  free(text);
  return rc;
}

static int sources_save(int count) {
  jw_buf b = {0};
  jw_raw(&b, "{\"sources\":[");
  for(int i = 0; i < count; i++) {
    jw_raw(&b, i ? ",{\"name\":" : "{\"name\":");
    jw_str(&b, catalog_list[i].name);
    jw_raw(&b, ",\"url\":");
    jw_str(&b, catalog_list[i].url);
    jw_raw(&b, "}");
  }
  jw_raw(&b, "]}");
  int rc = ex_write_json_atomic(CATALOGS_PATH, &b);
  jw_free(&b);
  return rc;
}

/* Source order can change while a catalog is open in a different browser. */
static int catalog_matches(const http_request_t *req, const char *url) {
  char key[32], current[32];
  if(!ex_arg(req, "catalogKey", key, sizeof(key))) return 1;
  snprintf(current, sizeof(current), "%016llx", (unsigned long long)fnv1a(url));
  return !strcmp(current, key);
}

static int sources_request(const http_request_t *req) {
  pthread_mutex_lock(&cfg_lock);
  int count = 0, rc = sources_load(&count), status = 200;
  char msg[160] = "";
  if(rc) { status = 500; snprintf(msg, sizeof(msg), "The catalog list is unreadable; the file was left as is"); }
  else if(ex_is_post(req)) {
    char url[1024], name[128], index[16];
    if(!ex_action_ok(req)) { status = 403; snprintf(msg, sizeof(msg), "Needs a confirmed request"); }
    else if(!strcmp(req->path, "/api/payloads/catalogs/add")) {
      ex_arg(req, "url", url, sizeof(url));
      ex_arg(req, "name", name, sizeof(name));
      int dup = 0;
      for(int i = 0; i < count; i++) dup |= !strcmp(catalog_list[i].url, url);
      if(!bfpilot_https_url_allowed(url, BFPILOT_HTTPS_ANY)) { status = 400; snprintf(msg, sizeof(msg), "Use an https:// link to a payload list (JSON)"); }
      else if(dup) { status = 409; snprintf(msg, sizeof(msg), "Already added"); }
      else if(count >= CATALOG_MAX_SOURCES) { status = 409; snprintf(msg, sizeof(msg), "The list is full"); }
      else {
        snprintf(catalog_list[count].url, sizeof(catalog_list[count].url), "%s", url);
        snprintf(catalog_list[count].name, sizeof(catalog_list[count].name), "%s", name[0] ? name : url + 8);
        count++;
        if(sources_save(count)) { status = 500; snprintf(msg, sizeof(msg), "Could not save the list"); }
      }
    } else if(!strcmp(req->path, "/api/payloads/catalogs/remove")) {
      ex_arg(req, "index", index, sizeof(index));
      int i = atoi(index);
      if(!index[0] || i < 0 || i >= count) { status = 404; snprintf(msg, sizeof(msg), "Not in the list"); }
      else if(!strcmp(catalog_list[i].url, DEFAULT_CATALOG_URL) || !catalog_matches(req, catalog_list[i].url)) {
        status = 409; snprintf(msg, sizeof(msg), "Selection changed. Refresh and try again.");
      } else {
        memmove(&catalog_list[i], &catalog_list[i + 1], sizeof(catalog_list[0]) * (size_t)(count - i - 1));
        count--;
        if(sources_save(count)) { status = 500; snprintf(msg, sizeof(msg), "Could not save the list"); }
      }
    } else if(!strcmp(req->path, "/api/payloads/catalogs/reset")) {
      snprintf(catalog_list[0].name, sizeof(catalog_list[0].name), DEFAULT_CATALOG_NAME);
      snprintf(catalog_list[0].url, sizeof(catalog_list[0].url), DEFAULT_CATALOG_URL);
      count = 1;
      if(sources_save(count)) { status = 500; snprintf(msg, sizeof(msg), "Could not save the list"); }
    } else { status = 404; snprintf(msg, sizeof(msg), "not found"); }
  }
  jw_buf b = {0};
  if(status == 200) {
    jw_raw(&b, "{\"ok\":true,\"sources\":[");
    for(int i = 0; i < count; i++) {
      jw_raw(&b, i ? ",{\"name\":" : "{\"name\":");
      jw_str(&b, catalog_list[i].name);
      jw_raw(&b, ",\"url\":");
      jw_str(&b, catalog_list[i].url);
      jw_fmt(&b, ",\"key\":\"%016llx\"", (unsigned long long)fnv1a(catalog_list[i].url));
      jw_fmt(&b, ",\"default\":%s}", strcmp(catalog_list[i].url, DEFAULT_CATALOG_URL) ? "false" : "true");
    }
    jw_raw(&b, "]}");
  }
  pthread_mutex_unlock(&cfg_lock);
  if(status != 200) return ex_send_error(req, status, msg);
  return ex_send_json(req, 200, &b);
}

static int source_by_index(const http_request_t *req, catalog_source_t *out) {
  char index[16];
  ex_arg(req, "source", index, sizeof(index));
  pthread_mutex_lock(&cfg_lock);
  int count = 0, rc = sources_load(&count), i = atoi(index);
  if(!rc && (!index[0] || i < 0 || i >= count)) rc = -ENOENT;
  if(!rc && !catalog_matches(req, catalog_list[i].url)) rc = -ESTALE;
  if(!rc) *out = catalog_list[i];
  pthread_mutex_unlock(&cfg_lock);
  return rc;
}

static void catalog_cache_path(const char *url, const char *kind, char *out, size_t size) {
  snprintf(out, size, "%s/catalog-%016llx-%s.json", CACHE_DIR, (unsigned long long)fnv1a(url), kind);
}

/* Cache file: {"url":...,"fetched_at":N,"body":<catalog JSON as fetched>} */
static int catalog_load(const char *url, int refresh, char **doc, size_t *doc_size, const char **body,
                        size_t *body_size, long long *fetched_at, int *stale, char *error, size_t error_size) {
  char path[512];
  catalog_cache_path(url, "list", path, sizeof(path));
  char *cached = NULL;
  size_t cached_size = 0;
  *stale = 0;
  *fetched_at = 0;
  jl_doc d;
  memset(&d, 0, sizeof(d));
  if(!ex_read_file(path, BFPILOT_CATALOG_MAX_BYTES + 4096, &cached, &cached_size)) {
    char check[1024] = "";
    if(!jl_parse(&d, cached, cached_size, 400000)) {
      jl_get_string(&d, jl_root(&d), "url", check, sizeof(check));
      *fetched_at = jl_get_int64(&d, jl_root(&d), "fetched_at", 0);
    }
    jl_free(&d);
    if(strcmp(check, url)) { free(cached); cached = NULL; *fetched_at = 0; }
  }
  long long age = ex_now() - *fetched_at;
  int want = !cached || refresh == 1 || (refresh == 2 && (age < 0 || age >= CATALOG_TTL_SEC));
  if(want) {
    char *raw = NULL;
    size_t raw_size = 0;
    bfpilot_https_info_t info;
    int rc = bfpilot_https_get(url, BFPILOT_HTTPS_ANY, BFPILOT_CATALOG_MAX_BYTES, "application/json", &raw, &raw_size, &info);
    bfpilot_catalog_t probe;
    char perr[128] = "";
    if(!rc) rc = bfpilot_catalog_parse(raw, raw_size, &probe, perr, sizeof(perr));
    if(!rc) bfpilot_catalog_free(&probe);
    if(!rc) {
      jw_buf b = {0};
      jw_raw(&b, "{\"url\":");
      jw_str(&b, url);
      jw_fmt(&b, ",\"fetched_at\":%lld,\"body\":", (long long)ex_now());
      jw_rawn(&b, raw, raw_size);
      jw_raw(&b, "}");
      free(raw);
      if(b.failed) { jw_free(&b); free(cached); return -ENOMEM; }
      else {
        (void)ex_mkdirs(CACHE_DIR);
        int saved = ex_write_cache_atomic(path, b.data, b.len);
        free(cached);
        if(saved && refresh) {
          jw_free(&b);
          snprintf(error, error_size, "Cannot save the catalog");
          return saved;
        }
        cached = b.data;
        cached_size = b.len;
        *fetched_at = ex_now();
      }
    } else {
      free(raw);
      snprintf(error, error_size, "%s", perr[0] ? perr : info.error[0] ? info.error : "Could not load the catalog");
      if(!cached) return rc;
      *stale = 1;
    }
  }
  if(jl_parse(&d, cached, cached_size, 400000)) { jl_free(&d); free(cached); return -EINVAL; }
  const jl_node *bn = jl_get(&d, jl_root(&d), "body");
  if(!bn) { jl_free(&d); free(cached); return -EINVAL; }
  *body = cached + bn->off;
  *body_size = bn->len;
  jl_free(&d);
  *doc = cached;
  *doc_size = cached_size;
  return 0;
}

typedef struct { char name[EX_NAME_CAP]; char id[96]; char version[64]; char sha256[65]; } local_item_t;

static int catalog_newer(const bfpilot_catalog_item_t *it, const char *version, const char *sha256) {
  int cmp = bfpilot_version_compare(it->version, version);
  return cmp > 0 || (cmp == 0 && it->checksum[0] && sha256[0] && strcasecmp(it->checksum, sha256));
}

/* Library files that came from this catalog, read once per request. */
static int local_items(const char *catalog_url, local_item_t **out) {
  int count = 0, cap = 0;
  *out = NULL;
  DIR *dir = bfpilot_open_dir(META_DIR, NULL);
  if(!dir) return errno == ENOENT ? 0 : -errno;
  int rc = 0;
  for(int entries = 0; ; entries++) {
    errno = 0;
    struct dirent *e = readdir(dir);
    if(!e) { rc = -errno; break; }
    if(entries >= 2 * LIBRARY_MAX_ENTRIES + 2) { rc = -E2BIG; break; }
    size_t n = strlen(e->d_name);
    if(n < 6 || n - 5 >= EX_NAME_CAP || strcmp(e->d_name + n - 5, ".json")) continue;
    local_item_t item;
    snprintf(item.name, sizeof(item.name), "%.*s", (int)(n - 5), e->d_name);
    if(!ex_payload_name(item.name)) continue;
    payload_meta_t m;
    int err = meta_load(item.name, &m);
    if(bfpilot_fs_fatal(-err)) { rc = err; break; }
    if(err || strcmp(m.source, "catalog") || strcmp(m.catalog_url, catalog_url)) continue;
    char path[1024];
    lib_path(path, sizeof(path), item.name);
    err = file_size(path, NULL, NULL);
    if(bfpilot_fs_fatal(-err)) { rc = err; break; }
    if(err) continue;
    snprintf(item.sha256, sizeof(item.sha256), "%s", m.sha256);
    snprintf(item.id, sizeof(item.id), "%s", m.catalog_id);
    snprintf(item.version, sizeof(item.version), "%s", m.version);
    if(count == cap) {
      int want = cap ? cap * 2 : 16;
      local_item_t *more = realloc(*out, (size_t)want * sizeof(*more));
      if(!more) { rc = -ENOMEM; break; }
      *out = more;
      cap = want;
    }
    (*out)[count++] = item;
  }
  closedir(dir);
  return rc ? rc : count;
}

static int catalog_request(const http_request_t *req) {
  catalog_source_t src;
  if(source_by_index(req, &src)) return ex_send_error(req, 404, "Unknown catalog");
  int refresh = (int)ex_arg_int(req, "refresh", 2);
  char *doc = NULL, error[192] = "";
  const char *body = NULL;
  size_t doc_size = 0, body_size = 0;
  long long fetched_at = 0;
  int stale = 0;
  int rc = catalog_load(src.url, refresh, &doc, &doc_size, &body, &body_size, &fetched_at, &stale, error, sizeof(error));
  if(rc) return ex_send_error(req, 502, error[0] ? error : "Could not load the catalog");
  bfpilot_catalog_t cat;
  char perr[128];
  rc = bfpilot_catalog_parse(body, body_size, &cat, perr, sizeof(perr));
  free(doc);
  if(rc) return ex_send_error(req, 502, perr);
  bfpilot_catalog_set_base(&cat, src.url);
  local_item_t *local;
  int local_count = local_items(src.url, &local);
  if(local_count < 0) {
    free(local);
    bfpilot_catalog_free(&cat);
    return ex_send_error(req, 500, "Could not read the installed payload list");
  }
  jw_buf b = {0};
  jw_raw(&b, "{\"ok\":true,\"source\":");
  jw_str(&b, src.name);
  jw_raw(&b, ",\"title\":");
  jw_str(&b, cat.name);
  jw_fmt(&b, ",\"fetched_at\":%lld,\"stale\":%s,\"rejected\":%d,\"has_icons\":%s,\"warning\":", fetched_at,
         stale ? "true" : "false", cat.rejected, cat.icons_url[0] ? "true" : "false");
  jw_str(&b, stale ? error : "");
  jw_raw(&b, ",\"payloads\":[");
  for(int i = 0; i < cat.count; i++) {
    const bfpilot_catalog_item_t *it = &cat.items[i];
    /* Library status: which local file came from this catalog item. */
    const char *installed = "", *installed_version = "", *installed_sha = "";
    for(int k = 0; k < local_count; k++) {
      if(strcmp(local[k].id, it->id)) continue;
      installed = local[k].name;
      installed_version = local[k].version;
      installed_sha = local[k].sha256;
      if(!strcmp(installed, it->filename)) break;
    }
    jw_raw(&b, i ? ",{" : "{");
    int f = 1;
    jw_key(&b, &f, "id"); jw_str(&b, it->id);
    jw_key(&b, &f, "name"); jw_str(&b, it->name);
    jw_key(&b, &f, "filename"); jw_str(&b, it->filename);
    jw_key(&b, &f, "version"); jw_str(&b, it->version);
    jw_key(&b, &f, "last_update"); jw_str(&b, it->last_update);
    jw_key(&b, &f, "description"); jw_str(&b, it->description);
    jw_key(&b, &f, "category"); jw_str(&b, it->category);
    jw_key(&b, &f, "author"); jw_str(&b, it->author);
    jw_key(&b, &f, "icon_key"); jw_str(&b, it->icon_key);
    jw_key(&b, &f, "details_url"); jw_str(&b, it->details_url);
    jw_key(&b, &f, "checksum"); jw_str(&b, it->checksum);
    jw_key(&b, &f, "installed"); jw_str(&b, installed);
    jw_key(&b, &f, "installed_version"); jw_str(&b, installed_version);
    jw_key(&b, &f, "update");
    jw_raw(&b, installed[0] && catalog_newer(it, installed_version, installed_sha) ? "true" : "false");
    jw_raw(&b, "}");
  }
  jw_raw(&b, "]}");
  free(local);
  bfpilot_catalog_free(&cat);
  return ex_send_json(req, 200, &b);
}

/* A catalog's cleaned icons document: the saved copy, fetched first when fetch
 * is set and the copy is older than a day (or refresh is set). */
static int icons_doc(const char *icons_url, int fetch, int refresh, char **doc, size_t *size) {
  char path[512];
  catalog_cache_path(icons_url, "icons", path, sizeof(path));
  struct stat st;
  int fresh = !lstat(path, &st) && ex_now() - (int64_t)st.st_mtime < CATALOG_TTL_SEC;
  if(fetch && (!fresh || refresh)) {
    char *raw = NULL, *clean = NULL;
    size_t raw_size = 0, clean_size = 0;
    bfpilot_https_info_t info;
    if(!bfpilot_https_get(icons_url, BFPILOT_HTTPS_ANY, BFPILOT_ICONS_MAX_BYTES, "application/json", &raw, &raw_size, &info) &&
       bfpilot_catalog_icons_clean(raw, raw_size, &clean, &clean_size) >= 0) {
      (void)ex_mkdirs(CACHE_DIR);
      (void)ex_write_cache_atomic(path, clean, clean_size);
    }
    free(raw);
    free(clean);
  }
  return ex_read_file(path, BFPILOT_ICONS_MAX_BYTES, doc, size);
}

static int icons_request(const http_request_t *req) {
  catalog_source_t src;
  if(source_by_index(req, &src)) return ex_send_error(req, 404, "Unknown catalog");
  char *doc = NULL, error[192] = "";
  const char *body = NULL;
  size_t doc_size = 0, body_size = 0;
  long long fetched_at = 0;
  int stale = 0;
  if(catalog_load(src.url, 0, &doc, &doc_size, &body, &body_size, &fetched_at, &stale, error, sizeof(error)))
    return ex_send_error(req, 404, "Load the catalog first");
  bfpilot_catalog_t cat;
  char perr[128];
  int rc = bfpilot_catalog_parse(body, body_size, &cat, perr, sizeof(perr));
  free(doc);
  if(rc) return ex_send_error(req, 502, perr);
  bfpilot_catalog_set_base(&cat, src.url);
  char icons_url[1024];
  snprintf(icons_url, sizeof(icons_url), "%s", cat.icons_url);
  bfpilot_catalog_free(&cat);
  if(!icons_url[0]) return websrv_send(req->fd, 200, "application/json", "{\"icons\":{}}", 12);
  char *cached = NULL;
  size_t cached_size = 0;
  if(icons_doc(icons_url, 1, ex_arg_int(req, "refresh", 0) == 1, &cached, &cached_size))
    return websrv_send(req->fd, 200, "application/json", "{\"icons\":{}}", 12);
  rc = websrv_send(req->fd, 200, "application/json", cached, cached_size);
  free(cached);
  return rc;
}

static int catalog_download_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Download needs a confirmed request");
  catalog_source_t src;
  if(source_by_index(req, &src)) return ex_send_error(req, 404, "Unknown catalog");
  char id[96], mode[16];
  ex_arg(req, "id", id, sizeof(id));
  ex_arg(req, "mode", mode, sizeof(mode));
  char *doc = NULL, error[192] = "";
  const char *body = NULL;
  size_t doc_size = 0, body_size = 0;
  long long fetched_at = 0;
  int stale = 0;
  if(catalog_load(src.url, 0, &doc, &doc_size, &body, &body_size, &fetched_at, &stale, error, sizeof(error)))
    return ex_send_error(req, 502, error[0] ? error : "Load the catalog first");
  bfpilot_catalog_t cat;
  char perr[128];
  int rc = bfpilot_catalog_parse(body, body_size, &cat, perr, sizeof(perr));
  free(doc);
  if(rc) return ex_send_error(req, 502, perr);
  job_spec_t *s = NULL;
  for(int i = 0; i < cat.count && !s; i++) {
    const bfpilot_catalog_item_t *it = &cat.items[i];
    if(strcmp(it->id, id)) continue;
    s = calloc(1, sizeof(*s));
    if(!s) break;
    snprintf(s->url, sizeof(s->url), "%s", it->url);
    s->policy = BFPILOT_HTTPS_ANY;
    snprintf(s->wanted, sizeof(s->wanted), "%s", it->filename);
    snprintf(s->mode, sizeof(s->mode), "%s", mode);
    snprintf(s->expect_sha, sizeof(s->expect_sha), "%s", it->checksum);
    snprintf(s->meta.source, sizeof(s->meta.source), "catalog");
    snprintf(s->meta.catalog_url, sizeof(s->meta.catalog_url), "%s", src.url);
    snprintf(s->meta.catalog_name, sizeof(s->meta.catalog_name), "%s", src.name);
    snprintf(s->meta.catalog_id, sizeof(s->meta.catalog_id), "%s", it->id);
    snprintf(s->meta.version, sizeof(s->meta.version), "%s", it->version);
  }
  bfpilot_catalog_free(&cat);
  if(!s) return ex_send_error(req, 404, "That payload is not in the catalog");
  if(is_self_asset(s->wanted)) { free(s); return ex_send_error(req, 400, "BFpilot is not added to its own payload library"); }
  return job_start(req, s);
}

/* ---------------------------------------------------------------- pictures */

#define ICON_MAX_BYTES (1u << 20)
#define ICON_TTL_SEC (7 * 24 * 3600)
#define ICON_MISS_TTL_SEC 3600
/* Tried in this order; PS5 projects often carry their home screen icon. */
static const char *const REPO_ICON_FILES[] = {"sce_sys/icon0.png", "icon0.png", "icon.png", "logo.png", NULL};
static pthread_mutex_t icon_lock = PTHREAD_MUTEX_INITIALIZER;

typedef int (*item_match_fn)(const bfpilot_catalog_item_t *item, const char *want);
static int match_id(const bfpilot_catalog_item_t *item, const char *want) { return !strcmp(item->id, want); }
static int match_repo(const bfpilot_catalog_item_t *item, const char *want) {
  return item->repo[0] && !strcasecmp(item->repo, want);
}

static int read_picture(const char *path, unsigned char **pic, size_t *size) {
  char *data = NULL;
  size_t n = 0;
  int rc = ex_read_file(path, ICON_MAX_BYTES, &data, &n);
  if(!rc && !bfpilot_image_type((const unsigned char *)data, n)) rc = -EINVAL;
  if(rc) { free(data); return rc; }
  *pic = (unsigned char *)data;
  *size = n;
  return 0;
}

/* The icon a catalog shows for its first item that matches. Without fetch only
 * saved copies are used. */
static int catalog_picture(const char *catalog_url, int fetch, item_match_fn match, const char *want,
                           unsigned char **pic, size_t *size) {
  char path[512], error[192];
  struct stat st;
  catalog_cache_path(catalog_url, "list", path, sizeof(path));
  if(!fetch && lstat(path, &st)) return -ENOENT;
  char *doc = NULL;
  const char *body = NULL;
  size_t doc_size = 0, body_size = 0;
  long long fetched_at = 0;
  int stale = 0;
  int rc = catalog_load(catalog_url, 0, &doc, &doc_size, &body, &body_size, &fetched_at, &stale, error, sizeof(error));
  if(rc) return rc;
  bfpilot_catalog_t cat;
  char perr[128], key[96] = "", icons_url[1024];
  rc = bfpilot_catalog_parse(body, body_size, &cat, perr, sizeof(perr));
  free(doc);
  if(rc) return rc;
  bfpilot_catalog_set_base(&cat, catalog_url);
  for(int i = 0; i < cat.count && !key[0]; i++)
    if(match(&cat.items[i], want))
      snprintf(key, sizeof(key), "%s", cat.items[i].icon_key[0] ? cat.items[i].icon_key : cat.items[i].id);
  snprintf(icons_url, sizeof(icons_url), "%s", cat.icons_url);
  bfpilot_catalog_free(&cat);
  if(!key[0] || !icons_url[0]) return -ENOENT;
  char *icons = NULL;
  size_t icons_size = 0;
  rc = icons_doc(icons_url, fetch, 0, &icons, &icons_size);
  if(!rc) rc = bfpilot_icons_find(icons, icons_size, key, pic, size);
  free(icons);
  return rc;
}

/* A picture from GitHub. *status is the HTTP status, 0 without an answer. */
static int fetch_picture(const char *url, unsigned char **pic, size_t *size, long *status) {
  char *data = NULL;
  size_t n = 0;
  bfpilot_https_info_t info;
  int rc = bfpilot_https_get(url, BFPILOT_HTTPS_GITHUB, ICON_MAX_BYTES, "image/png, image/jpeg, image/gif, image/webp",
                             &data, &n, &info);
  *status = info.status;
  if(!rc && !bfpilot_image_type((const unsigned char *)data, n)) rc = -EINVAL;
  if(rc) { free(data); return rc; }
  *pic = (unsigned char *)data;
  *size = n;
  return 0;
}

static void repo_icon_file(const char *repo, const char *suffix, char *out, size_t size) {
  char safe[160];
  size_t j = 0;
  /* '~' cannot occur in a repository name, so "a/b_c" and "a_b/c" differ. */
  for(size_t i = 0; repo[i] && j + 1 < sizeof(safe); i++)
    safe[j++] = repo[i] == '/' ? '~' : (char)tolower((unsigned char)repo[i]);
  safe[j] = 0;
  snprintf(out, size, "%s/github/%s%s", CACHE_DIR, safe, suffix);
}

/* The project picture of repo, looked up again after a week. A failed lookup
 * is not repeated for an hour. Call with icon_lock held. */
static int repo_picture_locked(const char *repo, int fetch, unsigned char **pic, size_t *size) {
  char path[512], miss[512], url[512];
  struct stat st;
  repo_icon_file(repo, ".icon", path, sizeof(path));
  repo_icon_file(repo, ".none", miss, sizeof(miss));
  int have = !lstat(path, &st), fresh = have && ex_now() - (int64_t)st.st_mtime < ICON_TTL_SEC;
  if(fresh || (have && !fetch)) return read_picture(path, pic, size);
  if(!fetch || (!lstat(miss, &st) && ex_now() - (int64_t)st.st_mtime < ICON_MISS_TTL_SEC))
    return have ? read_picture(path, pic, size) : -ENOENT;
  int rc = -ENOENT, offline = 0;
  catalog_source_t *sources = malloc(sizeof(catalog_source_t) * CATALOG_MAX_SOURCES);
  int count = 0;
  if(sources) {
    pthread_mutex_lock(&cfg_lock);
    if(!sources_load(&count)) memcpy(sources, catalog_list, sizeof(catalog_source_t) * (size_t)count);
    else count = 0;
    pthread_mutex_unlock(&cfg_lock);
  }
  for(int i = 0; rc && i < count; i++) rc = catalog_picture(sources[i].url, 1, match_repo, repo, pic, size);
  free(sources);
  for(int i = 0; rc && !offline && REPO_ICON_FILES[i]; i++) {
    long status = 0;
    snprintf(url, sizeof(url), "https://raw.githubusercontent.com/%s/HEAD/%s", repo, REPO_ICON_FILES[i]);
    rc = fetch_picture(url, pic, size, &status);
    offline = rc && !status; /* the other tries would fail the same way */
  }
  if(rc && !offline) {
    long status = 0;
    snprintf(url, sizeof(url), "https://github.com/%.*s.png?size=128", (int)strcspn(repo, "/"), repo);
    rc = fetch_picture(url, pic, size, &status);
    offline = rc && !status;
  }
  (void)ex_mkdirs(CACHE_DIR "/github");
  if(!rc) {
    if(ex_write_cache_atomic(path, *pic, *size)) bfpilot_log("payloads: could not save the picture of %s", repo);
    (void)unlink(miss);
    return 0;
  }
  if(!offline) (void)ex_write_cache_atomic(miss, "none\n", 5);
  return have ? read_picture(path, pic, size) : rc;
}

/* The picture of a library file, from where it came from. */
static int payload_picture(const payload_meta_t *m, int fetch, unsigned char **pic, size_t *size) {
  if(!strcmp(m->source, "catalog") && m->catalog_url[0] && m->catalog_id[0])
    return catalog_picture(m->catalog_url, fetch, match_id, m->catalog_id, pic, size);
  if(!strcmp(m->source, "github") && m->repo[0]) {
    pthread_mutex_lock(&icon_lock);
    int rc = repo_picture_locked(m->repo, fetch, pic, size);
    pthread_mutex_unlock(&icon_lock);
    return rc;
  }
  return -ENOENT;
}

static void save_payload_icon(const char *name, const unsigned char *pic, size_t size) {
  char path[1024];
  icon_path(path, sizeof(path), name);
  pthread_mutex_lock(&cfg_lock); /* not for a file that was deleted meanwhile */
  if(bfpilot_payloads_exists(name) && ex_write_file_atomic(path, pic, size))
    bfpilot_log("payloads: could not save the picture of %s", name);
  pthread_mutex_unlock(&cfg_lock);
}

/* A missing picture never fails the download. */
static void payload_icon_after_download(const char *name, const payload_meta_t *m) {
  unsigned char *pic = NULL;
  size_t size = 0;
  if(!payload_picture(m, 1, &pic, &size)) save_payload_icon(name, pic, size);
  free(pic);
}

static int send_picture(const http_request_t *req, unsigned char *pic, size_t size) {
  int rc = websrv_send(req->fd, 200, bfpilot_image_type(pic, size), (const char *)pic, size);
  free(pic);
  return rc;
}

static int payload_icon_request(const http_request_t *req) {
  char name[EX_NAME_CAP], path[1024];
  if(!ex_arg(req, "name", name, sizeof(name)) || !ex_payload_name(name)) return ex_send_error(req, 400, "Invalid payload");
  unsigned char *pic = NULL;
  size_t size = 0;
  icon_path(path, sizeof(path), name);
  int rc = bfpilot_payloads_exists(name) ? read_picture(path, &pic, &size) : -ENOENT;
  if(rc == -ENOENT && bfpilot_payloads_exists(name)) {
    /* Downloaded before pictures were kept: take it from the saved lists. */
    payload_meta_t m;
    if(!meta_load(name, &m) && !(rc = payload_picture(&m, 0, &pic, &size))) save_payload_icon(name, pic, size);
  }
  if(rc) return ex_send_error(req, 404, "No picture for this payload");
  return send_picture(req, pic, size);
}

static int github_icon_request(const http_request_t *req) {
  char input[300], repo[128];
  if(!ex_arg(req, "repo", input, sizeof(input)) || normalize_slug(input, repo, sizeof(repo)))
    return ex_send_error(req, 400, "Invalid repository");
  unsigned char *pic = NULL;
  size_t size = 0;
  pthread_mutex_lock(&icon_lock);
  int rc = repo_picture_locked(repo, 1, &pic, &size);
  pthread_mutex_unlock(&icon_lock);
  if(rc) return ex_send_error(req, 404, "No picture for this repository");
  return send_picture(req, pic, size);
}

/* ---------------------------------------------------------------- updates */

static int updates_request(const http_request_t *req) {
  /* refresh=1 is the user's "Check for updates": fetch each source once. */
  int refresh = ex_arg_int(req, "refresh", 0) ? 1 : 0;
  char (*seen)[1024] = calloc(64, 1024);
  int seen_count = 0, unavailable[64] = {0};
  if(!seen) return ex_send_error(req, 500, "Out of memory");
  DIR *dir = bfpilot_open_dir(BFPILOT_PAYLOAD_DIR, NULL);
  int first = 1, checked = 0, failed = !dir && errno != ENOENT;
  jw_buf b = {0};
  jw_raw(&b, "{\"ok\":true,\"updates\":[");
  for(int entries = 0; dir; entries++) {
    errno = 0;
    struct dirent *e = readdir(dir);
    if(!e) { if(errno) failed++; break; }
    if(entries >= LIBRARY_MAX_ENTRIES + 3) { failed++; break; }
    if(!ex_payload_name(e->d_name)) continue;
    payload_meta_t m;
    int err = meta_load(e->d_name, &m);
    if(bfpilot_fs_fatal(-err)) { failed++; break; }
    if(err) { if(err != -ENOENT) failed++; continue; }
    int github = !strcmp(m.source, "github");
    if(!github && strcmp(m.source, "catalog")) continue;
    const char *key = github ? m.repo : m.catalog_url;
    if(!key[0]) { failed++; continue; }
    /* A stale source stays unavailable for every entry in this check. */
    int slot = 0;
    for(; slot < seen_count; slot++)
      if(!(github ? strcasecmp(seen[slot], key) : strcmp(seen[slot], key))) break;
    if(slot >= 64 || unavailable[slot]) { failed++; continue; }
    int fetch = slot == seen_count ? refresh : 0;
    if(slot == seen_count) snprintf(seen[seen_count++], sizeof(seen[0]), "%s", key);
    char latest[96] = "", error[192], *doc = NULL;
    int newer = 0, stale = 0;
    size_t size = 0;
    if(github) {
      err = gh_releases(m.repo, fetch, &doc, &size, &stale, error, sizeof(error), NULL);
    } else {
      const char *body = NULL;
      size_t body_size = 0;
      long long fetched = 0;
      err = catalog_load(m.catalog_url, fetch, &doc, &size, &body, &body_size, &fetched, &stale, error, sizeof(error));
      if(!err && !stale) {
        bfpilot_catalog_t cat;
        err = bfpilot_catalog_parse(body, body_size, &cat, error, sizeof(error));
        if(!err) {
          for(int i = 0; i < cat.count; i++) {
            const bfpilot_catalog_item_t *it = &cat.items[i];
            if(strcmp(it->id, m.catalog_id)) continue;
            if(it->version[0]) snprintf(latest, sizeof(latest), "%s", it->version);
            else if(it->checksum[0] && m.sha256[0]) snprintf(latest, sizeof(latest), "SHA-256");
            newer = catalog_newer(it, m.version, m.sha256);
            break;
          }
          bfpilot_catalog_free(&cat);
        }
      }
    }
    if(github && !err && !stale) {
      jl_doc d;
      err = jl_parse(&d, doc, size, 200000);
      if(!err) {
        /* Newest release (GitHub lists newest first) that still ships this file. */
        for(const jl_node *r = jl_first(&d, jl_get(&d, jl_root(&d), "releases")); r && !latest[0]; r = jl_next(&d, r)) {
          for(const jl_node *a = jl_first(&d, jl_get(&d, r, "assets")); a; a = jl_next(&d, a)) {
            char name[EX_NAME_CAP];
            if(!jl_get_string(&d, a, "name", name, sizeof(name)) && !strcmp(name, m.asset)) {
              jl_get_string(&d, r, "tag", latest, sizeof(latest));
              break;
            }
          }
        }
      }
      jl_free(&d);
      newer = latest[0] && bfpilot_version_compare(latest, m.tag) > 0;
    }
    free(doc);
    if(err || stale) {
      unavailable[slot] = 1;
      failed++;
      continue;
    }
    if(!latest[0]) { failed++; continue; }
    checked++;
    if(!newer) continue;
    jw_raw(&b, first ? "{" : ",{");
    first = 0;
    int f = 1;
    jw_key(&b, &f, "name"); jw_str(&b, e->d_name);
    jw_key(&b, &f, "source"); jw_str(&b, m.source);
    jw_key(&b, &f, "current"); jw_str(&b, m.version);
    jw_key(&b, &f, "latest"); jw_str(&b, latest);
    jw_key(&b, &f, "repo"); jw_str(&b, m.repo);
    jw_key(&b, &f, "asset"); jw_str(&b, m.asset);
    jw_key(&b, &f, "catalog_url"); jw_str(&b, m.catalog_url);
    jw_key(&b, &f, "catalog_id"); jw_str(&b, m.catalog_id);
    jw_raw(&b, "}");
  }
  if(dir) closedir(dir);
  free(seen);
  jw_fmt(&b, "],\"checked\":%d,\"failed\":%d}", checked, failed);
  return ex_send_json(req, 200, &b);
}
#else
int bfpilot_payload_download_busy(void) { return 0; }
#endif /* BFPILOT_ENABLE_HTTPS */

/* ---------------------------------------------------------------- routing */

int bfpilot_payloads_route(const http_request_t *req, const char *body, size_t body_size, int *handled) {
  (void)body; (void)body_size;
  *handled = 1;
  const char *p = req->path;
  int post = ex_is_post(req);
  if(!strcmp(p, "/api/payloads/library")) return library_request(req);
  if(post && !strcmp(p, "/api/payloads/import")) return import_request(req);
  if(post && !strcmp(p, "/api/payloads/delete")) return delete_request(req);
  if(post && !strcmp(p, "/api/payloads/favorite")) return favorite_request(req);
  if(post && !strcmp(p, "/api/payloads/launch")) return launch_request(req);
#ifdef BFPILOT_ENABLE_HTTPS
  if(!strncmp(p, "/api/payloads/github/repos", 26)) return repos_request(req);
  if(!strcmp(p, "/api/payloads/github/releases")) return releases_request(req);
  if(post && !strcmp(p, "/api/payloads/github/download")) return github_download_request(req);
  if(!strncmp(p, "/api/payloads/catalogs", 22)) return sources_request(req);
  if(!strcmp(p, "/api/payloads/catalog")) return catalog_request(req);
  if(!strcmp(p, "/api/payloads/catalog/icons")) return icons_request(req);
  if(!strcmp(p, "/api/payloads/icon")) return payload_icon_request(req);
  if(!strcmp(p, "/api/payloads/github/icon")) return github_icon_request(req);
  if(post && !strcmp(p, "/api/payloads/catalog/download")) return catalog_download_request(req);
  if(!strcmp(p, "/api/payloads/job")) return job_request(req);
  if(post && !strcmp(p, "/api/payloads/job/cancel")) return job_cancel_request(req);
  if(!strcmp(p, "/api/payloads/updates")) return updates_request(req);
#endif
  *handled = 0;
  return 0;
}
