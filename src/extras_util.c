/*
 * BFpilot - helpers shared by the 0.5.0 extras. See extras_util.h.
 */
#include "extras_util.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "url_codec.h"

int ex_mkdirs(const char *path) {
  char tmp[1024];
  if(!path || snprintf(tmp, sizeof(tmp), "%s", path) >= (int)sizeof(tmp)) return -ENAMETOOLONG;
  if(!tmp[0]) return -EINVAL;
  for(char *p = tmp + 1; ; p++) {
    if(*p && *p != '/') continue;
    char end = *p;
    *p = 0;
    if(mkdir(tmp, 0755)) {
      if(errno != EEXIST) return -errno;
      struct stat st;
      if(lstat(tmp, &st)) return -errno;
      if(!S_ISDIR(st.st_mode)) return -ENOTDIR;
    }
    if(!end) return 0;
    *p = '/';
  }
}

int ex_read_file(const char *path, size_t max, char **out, size_t *size) {
  *out = NULL;
  if(size) *size = 0;
  int fd = open(path, O_RDONLY | O_NOFOLLOW);
  if(fd < 0) return -errno;
  struct stat st;
  if(fstat(fd, &st)) { int e = errno; close(fd); return -e; }
  if(!S_ISREG(st.st_mode)) { close(fd); return -EINVAL; }
  if((uint64_t)st.st_size > max) { close(fd); return -EFBIG; }
  size_t want = (size_t)st.st_size;
  char *data = malloc(want + 1);
  if(!data) { close(fd); return -ENOMEM; }
  size_t used = 0;
  while(used < want) {
    ssize_t n = read(fd, data + used, want - used);
    if(n < 0 && errno == EINTR) continue;
    if(n < 0) { int e = errno; free(data); close(fd); return -e; }
    if(n == 0) break;
    used += (size_t)n;
  }
  close(fd);
  data[used] = 0;
  *out = data;
  if(size) *size = used;
  return 0;
}

static int write_atomic(const char *path, const void *data, size_t size, int unique) {
  char tmp[1100], dir[1024];
  if(snprintf(tmp, sizeof(tmp), "%s.tmp%s", path, unique ? "-XXXXXX" : "") >= (int)sizeof(tmp)) return -ENAMETOOLONG;
  snprintf(dir, sizeof(dir), "%s", path);
  char *slash = strrchr(dir, '/');
  if(!slash) return -EINVAL;
  *slash = 0;
  int rc = ex_mkdirs(dir);
  if(rc) return rc;
  int fd = unique ? mkstemp(tmp) : open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
  if(fd < 0) return -errno;
  const char *p = data;
  size_t done = 0;
  while(done < size) {
    ssize_t n = write(fd, p + done, size - done);
    if(n < 0 && errno == EINTR) continue;
    if(n <= 0) { rc = n < 0 ? -errno : -EIO; break; }
    done += (size_t)n;
  }
  if(!rc && fsync(fd)) rc = -errno;
  if(close(fd) && !rc) rc = -errno;
  if(!rc && rename(tmp, path)) rc = -errno;
  if(rc) { unlink(tmp); return rc; }
  int dfd = open(dir, O_RDONLY);
  if(dfd >= 0) { (void)fsync(dfd); close(dfd); }
  return 0;
}

/* Two requests may save the same file. They share its temporary name, so one
 * waits for the other. */
int ex_write_file_atomic(const char *path, const void *data, size_t size) {
  static pthread_mutex_t write_lock = PTHREAD_MUTEX_INITIALIZER;
  pthread_mutex_lock(&write_lock);
  int rc = write_atomic(path, data, size, 0);
  pthread_mutex_unlock(&write_lock);
  return rc;
}

int ex_write_cache_atomic(const char *path, const void *data, size_t size) {
  return write_atomic(path, data, size, 1);
}

int ex_write_json_atomic(const char *path, const jw_buf *b) {
  if(b->failed || !b->data) return -ENOMEM;
  return ex_write_file_atomic(path, b->data, b->len);
}

static void drain(int fd, size_t remaining) {
  char buf[4096];
  while(remaining) {
    ssize_t n = recv(fd, buf, remaining < sizeof(buf) ? remaining : sizeof(buf), 0);
    if(n < 0 && errno == EINTR) continue;
    if(n <= 0) break;
    remaining -= (size_t)n;
  }
}

int ex_read_body(const http_request_t *req, const char *initial, size_t initial_size,
                 size_t content_size, size_t max, char **out) {
  *out = NULL;
  if(initial_size > content_size) initial_size = content_size;
  if(content_size > max) {
    drain(req->fd, content_size - initial_size);
    return -EFBIG;
  }
  char *body = calloc(1, content_size + 1);
  if(!body) { drain(req->fd, content_size - initial_size); return -ENOMEM; }
  if(initial_size) memcpy(body, initial, initial_size);
  size_t used = initial_size;
  while(used < content_size) {
    ssize_t n = recv(req->fd, body + used, content_size - used, 0);
    if(n < 0 && errno == EINTR) continue;
    if(n <= 0) { free(body); return n < 0 ? -errno : -ECONNRESET; }
    used += (size_t)n;
  }
  *out = body;
  return 0;
}

int ex_arg(const http_request_t *req, const char *name, char *out, size_t size) {
  if(size) out[0] = 0;
  return websrv_get_query_arg(req, name, out, size) == 1;
}

long long ex_arg_int(const http_request_t *req, const char *name, long long fallback) {
  char buf[32];
  if(!ex_arg(req, name, buf, sizeof(buf)) || !buf[0]) return fallback;
  char *end = NULL;
  long long v = strtoll(buf, &end, 10);
  return end && !*end ? v : fallback;
}

int ex_is_post(const http_request_t *req) { return !strcmp(req->method, "POST"); }

int ex_action_ok(const http_request_t *req) {
  return ex_is_post(req) && !strcmp(req->action, BFPILOT_EXTRAS_ACTION);
}

int ex_send_json(const http_request_t *req, int status, jw_buf *b) {
  int rc;
  if(b->failed || !b->data) rc = websrv_send_error_json(req->fd, 500, "out of memory");
  else rc = websrv_send(req->fd, status, "application/json", b->data, b->len);
  jw_free(b);
  return rc;
}

int ex_send_error(const http_request_t *req, int status, const char *message) {
  jw_buf b = {0};
  jw_raw(&b, "{\"ok\":false,\"error\":");
  jw_str(&b, message);
  jw_raw(&b, "}");
  return ex_send_json(req, status, &b);
}

int ex_send_ok(const http_request_t *req, const char *message) {
  jw_buf b = {0};
  jw_raw(&b, "{\"ok\":true,\"message\":");
  jw_str(&b, message ? message : "");
  jw_raw(&b, "}");
  return ex_send_json(req, 200, &b);
}

int ex_safe_name(const char *name) {
  size_t n = name ? strlen(name) : 0;
  if(!n || n >= EX_NAME_CAP || name[0] == '.') return 0;
  for(size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)name[i];
    if(c < 0x20 || c == 0x7f || c == '/' || c == '\\' || c == ':') return 0;
  }
  return 1;
}

int ex_payload_name(const char *name) {
  if(!ex_safe_name(name)) return 0;
  const char *dot = strrchr(name, '.');
  return dot && (!strcasecmp(dot, ".elf") || !strcasecmp(dot, ".bin") || !strcasecmp(dot, ".js"));
}

int64_t ex_now(void) { return (int64_t)time(NULL); }
