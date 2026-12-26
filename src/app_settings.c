/*
 * BFpilot - user settings, finish notices, console facts and cache.
 * See app_settings.h. Written for BFpilot (MIT).
 */
#include "app_settings.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "diag.h"
#include "extras_util.h"
#include "fs_at.h"
#include "fs_errors.h"
#include "notify.h"
#include "paths.h"
#include "platform.h"

#define SETTINGS_PATH BFPILOT_DATA_DIR "/settings.json"
#define CACHE_DIR BFPILOT_DATA_DIR "/cache"

static const char *const text_sizes[] = {"normal", "large", "xlarge", NULL};
static const char *const copy_modes[] = {"both", "paste", "folder", NULL};

const char *const bfpilot_feature_names[BFPILOT_FEATURES] = {"packages", "payloads", "storage", "fan"};

typedef struct { int notify_jobs, fullscreen, features[BFPILOT_FEATURES]; char text_size[12], copy_mode[12]; } prefs_t;

static pthread_mutex_t prefs_lock = PTHREAD_MUTEX_INITIALIZER;

static int one_of(const char *const *list, const char *value) {
  for(; *list; list++) if(!strcmp(value, *list)) return 1;
  return 0;
}

/* A missing or damaged file means the defaults. */
static void prefs_load(prefs_t *p) {
  p->notify_jobs = 1;
  p->fullscreen = 0;
  for(int i = 0; i < BFPILOT_FEATURES; i++) p->features[i] = 0;
  snprintf(p->text_size, sizeof(p->text_size), "normal");
  snprintf(p->copy_mode, sizeof(p->copy_mode), "paste");
  char *text = NULL;
  size_t size = 0;
  if(ex_read_file(SETTINGS_PATH, 4096, &text, &size)) return;
  jl_doc d;
  if(!jl_parse(&d, text, size, 32)) {
    char value[12];
    p->notify_jobs = jl_get_bool(&d, jl_root(&d), "notify_jobs", 1);
    p->fullscreen = jl_get_bool(&d, jl_root(&d), "fullscreen", 0);
    for(int i = 0; i < BFPILOT_FEATURES; i++)
      p->features[i] = jl_get_bool(&d, jl_root(&d), bfpilot_feature_names[i], 0);
    if(!jl_get_string(&d, jl_root(&d), "text_size", value, sizeof(value)) && one_of(text_sizes, value))
      snprintf(p->text_size, sizeof(p->text_size), "%s", value);
    if(!jl_get_string(&d, jl_root(&d), "copy_mode", value, sizeof(value)) && one_of(copy_modes, value))
      snprintf(p->copy_mode, sizeof(p->copy_mode), "%s", value);
  }
  jl_free(&d);
  free(text);
}

/* The opening brace and "ok" are the caller's. */
static void prefs_write(jw_buf *b, const prefs_t *p) {
  jw_fmt(b, "\"notify_jobs\":%s,\"fullscreen\":%s,\"text_size\":\"%s\",\"copy_mode\":\"%s\"", p->notify_jobs ? "true" : "false",
         p->fullscreen ? "true" : "false", p->text_size, p->copy_mode);
  for(int i = 0; i < BFPILOT_FEATURES; i++)
    jw_fmt(b, ",\"%s\":%s", bfpilot_feature_names[i], p->features[i] ? "true" : "false");
  jw_raw(b, "}");
}

static int prefs_save(const prefs_t *p) {
  jw_buf b = {0};
  jw_raw(&b, "{");
  prefs_write(&b, p);
  int rc = ex_write_json_atomic(SETTINGS_PATH, &b);
  jw_free(&b);
  return rc;
}

void bfpilot_settings_features(int on[BFPILOT_FEATURES]) {
  prefs_t p;
  pthread_mutex_lock(&prefs_lock);
  prefs_load(&p);
  pthread_mutex_unlock(&prefs_lock);
  memcpy(on, p.features, sizeof(p.features));
}

void bfpilot_settings_copy_mode(char *out, size_t size) {
  prefs_t p;
  pthread_mutex_lock(&prefs_lock);
  prefs_load(&p);
  pthread_mutex_unlock(&prefs_lock);
  snprintf(out, size, "%s", p.copy_mode);
}

int bfpilot_settings_save_feature(int feature, int on) {
  prefs_t p;
  pthread_mutex_lock(&prefs_lock);
  prefs_load(&p);
  p.features[feature] = on != 0;
  int rc = prefs_save(&p);
  pthread_mutex_unlock(&prefs_lock);
  return rc;
}

static int prefs_request(const http_request_t *req) {
  prefs_t p;
  pthread_mutex_lock(&prefs_lock);
  prefs_load(&p);
  pthread_mutex_unlock(&prefs_lock);
  jw_buf b = {0};
  jw_raw(&b, "{\"ok\":true,");
  prefs_write(&b, &p);
  return ex_send_json(req, 200, &b);
}

/* Changes only the settings named in the request. */
static int prefs_save_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
  char size[12] = "", copy[12] = "";
  int has_size = ex_arg(req, "text_size", size, sizeof(size)), has_copy = ex_arg(req, "copy_mode", copy, sizeof(copy));
  long long notify = ex_arg_int(req, "notify_jobs", -1), fullscreen = ex_arg_int(req, "fullscreen", -1);
  if((has_size && !one_of(text_sizes, size)) || (has_copy && !one_of(copy_modes, copy)) || (!has_size && !has_copy && notify < 0 && fullscreen < 0))
    return ex_send_error(req, 400, "Unknown setting");
  prefs_t p;
  pthread_mutex_lock(&prefs_lock);
  prefs_load(&p);
  if(has_size) snprintf(p.text_size, sizeof(p.text_size), "%s", size);
  if(has_copy) snprintf(p.copy_mode, sizeof(p.copy_mode), "%s", copy);
  if(notify >= 0) p.notify_jobs = notify != 0;
  if(fullscreen >= 0) p.fullscreen = fullscreen != 0;
  int rc = prefs_save(&p);
  pthread_mutex_unlock(&prefs_lock);
  return rc ? ex_send_error(req, 500, "Could not save the setting") : ex_send_ok(req, "Saved");
}

void bfpilot_notify_job(const char *title, const char *detail, long elapsed_ms) {
  if(elapsed_ms < BFPILOT_NOTIFY_JOB_MS) return;
  prefs_t p;
  pthread_mutex_lock(&prefs_lock);
  prefs_load(&p);
  pthread_mutex_unlock(&prefs_lock);
  if(p.notify_jobs) bfpilot_notify(title, detail ? detail : "");
}

void bfpilot_lan_ip(char *out, size_t size) {
  struct ifaddrs *list = NULL;
  out[0] = 0;
  if(getifaddrs(&list)) return;
  for(struct ifaddrs *i = list; i; i = i->ifa_next) {
    if(!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK)) continue;
    struct sockaddr_in *sa = (struct sockaddr_in *)i->ifa_addr;
    if(inet_ntop(AF_INET, &sa->sin_addr, out, (socklen_t)size) && strncmp(out, "169.254.", 8)) break;
    out[0] = 0;
  }
  freeifaddrs(list);
}

/* ---- cache: saved catalogs, GitHub lists and their icons ---- */

/* Counts, or removes, the plain files of one cache folder. Links and other
 * folders are left alone. */
static int cache_folder(const char *path, int remove, uint64_t *bytes, int *failed) {
  int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if(fd < 0) return errno == ENOENT ? 0 : -errno;
  DIR *dir = fdopendir(fd);
  if(!dir) { int rc = -errno; close(fd); return rc; }
  int rc = 0;
  for(int seen = 0;; seen++) {
    errno = 0;
    struct dirent *e = readdir(dir);
    if(!e) { rc = -errno; break; }
    if(seen >= 10000) { rc = -E2BIG; break; }
    struct stat st;
    if(bfpilot_fs_fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW)) {
      if(bfpilot_fs_fatal(errno)) { rc = -errno; break; }
      if(errno != ENOENT) ++*failed;
      continue;
    }
    if(!S_ISREG(st.st_mode)) continue;
    if(remove && bfpilot_fs_unlinkat(fd, e->d_name, 0)) {
      if(bfpilot_fs_fatal(errno)) { rc = -errno; break; }
      if(errno != ENOENT) ++*failed;
    } else *bytes += (uint64_t)st.st_size;
  }
  if(closedir(dir) && !rc) rc = -errno;
  return rc;
}

static int cache_walk(int remove, uint64_t *bytes, int *failed) {
  *bytes = 0;
  *failed = 0;
  int rc = cache_folder(CACHE_DIR, remove, bytes, failed);
  return rc ? rc : cache_folder(CACHE_DIR "/github", remove, bytes, failed);
}

static int cache_clear_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
  uint64_t bytes;
  int failed, rc = cache_walk(1, &bytes, &failed);
  bfpilot_log("settings: cache cleared bytes=%llu failed=%d rc=%d", (unsigned long long)bytes, failed, rc);
  return rc || failed ? ex_send_error(req, 500, "Some cache files could not be removed") : ex_send_ok(req, "Cache cleared");
}

/* ---- console facts ---- */

static uint64_t own_memory(void) {
  enum { MAX = 1024 };
  bfpilot_proc_t *list = malloc(MAX * sizeof(*list));
  uint64_t bytes = 0;
  int n = list ? bfpilot_platform_processes(list, MAX) : 0;
  for(int i = 0; i < n; i++) if(list[i].pid == (int)getpid()) bytes = list[i].rss_bytes;
  free(list);
  return bytes;
}

static int console_request(const http_request_t *req) {
  char firmware[16] = "", model[64] = "", ip[64];
  int64_t boot = 0, usec = 0;
  uint64_t cache;
  int failed;
  if(bfpilot_platform_firmware(firmware, sizeof(firmware))) firmware[0] = 0;
  if(bfpilot_platform_model(model, sizeof(model))) model[0] = 0;
  if(bfpilot_platform_boot_time(&boot, &usec)) boot = 0;
  bfpilot_lan_ip(ip, sizeof(ip));
  int cache_error = cache_walk(0, &cache, &failed);
  int64_t up = boot ? ex_now() - boot : -1;
  jw_buf b = {0};
  jw_raw(&b, "{\"ok\":true,\"firmware\":");
  jw_str(&b, firmware);
  jw_raw(&b, ",\"model\":");
  jw_str(&b, model);
  jw_raw(&b, ",\"ip\":");
  jw_str(&b, ip);
  jw_fmt(&b, ",\"uptime_s\":%lld,\"memory\":%llu,\"cache\":", (long long)(up >= 0 ? up : -1),
         (unsigned long long)own_memory());
  if(cache_error || failed) jw_raw(&b, "null}");
  else jw_fmt(&b, "%llu}", (unsigned long long)cache);
  return ex_send_json(req, 200, &b);
}

int bfpilot_app_settings_route(const http_request_t *req, int *handled) {
  *handled = 1;
  const char *p = req->path;
  if(!strcmp(p, "/api/settings/prefs")) return ex_is_post(req) ? prefs_save_request(req) : prefs_request(req);
  if(!strcmp(p, "/api/settings/console")) return console_request(req);
  if(ex_is_post(req) && !strcmp(p, "/api/settings/cache/clear")) return cache_clear_request(req);
  *handled = 0;
  return 0;
}
