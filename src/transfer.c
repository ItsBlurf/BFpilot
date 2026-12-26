#include "url_codec.h"
#include "fs_at.h"
#include "fs_errors.h"
/*
 * BFpilot - file-manager copy/move/delete primitives and API.
 */

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "app_settings.h"
#include "diag.h"
#include "notify.h"
#include "archive_worker.h"
#include "fs.h"
#include "mime.h"
#include "smb.h"
#include "remote_io.h"
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
#include "ntfs_mount.h"
#include "ntfs_routes.h"
#endif
#include "random_bytes.h"
#ifdef BFPILOT_ENABLE_NET_READ
#include "net_records.h"
#endif
#include "path_ops.h"
#include "tree_chmod.h"
#include "tree_walk.h"
#include "staging.h"
#include "paths.h"
#include "payload_launch.h"
#include "platform.h"
#include "pkg_file.h"
#include "pkg_install.h"
#include "search.h"
#include "text_format.h"
#include "transfer.h"
#include "websrv.h"

#ifndef BFPILOT_TRANSFER_BUF_SIZE
#define BFPILOT_TRANSFER_BUF_SIZE (4 * 1024 * 1024)
#endif

/*
 * Upload buffer — single-buffer STOR only (no double-buffer writer on PS4/PS5;
 * zftpd/ftpsrv lessons: double-buffer + small RCVBUF stalls TCP).
 *
 * 2 MiB (was 1 MiB): fewer write()s into PFS crypto on write-bound firmwares
 * while keeping the same recv→write cadence that reopens the TCP window after
 * each disk write. Still far below multi-GB fallocate stalls.
 */
#ifndef BFPILOT_UPLOAD_BUF_SIZE
#define BFPILOT_UPLOAD_BUF_SIZE (2 * 1024 * 1024)
#endif

#define COPY_BUF_SIZE   BFPILOT_TRANSFER_BUF_SIZE
#define UPLOAD_BUF_SIZE BFPILOT_UPLOAD_BUF_SIZE
#define BFPILOT_IO_ALIGNMENT 0x4000U
#define BFPILOT_COPY_PIPELINE_MIN_SIZE (256ULL * 1024ULL * 1024ULL)
#define BFPILOT_WRITEBACK_SYNC_BYTES (256ULL * 1024ULL * 1024ULL)
#define BFPILOT_TEXT_MAX_SIZE (5U * 1024U * 1024U)
#define BFPILOT_ACTION_FORM_MAX_SIZE (64U * 1024U)
#define BFPILOT_DOWNLOAD_FORM_MAX_SIZE (4U * 1024U * 1024U)
#define BFPILOT_DOWNLOAD_MAX_PATHS 2048U
#define BFPILOT_DOWNLOAD_BUF_SIZE (2U * 1024U * 1024U)
#define BFPILOT_DOWNLOAD_PREPARE_TTL 120
#define BFPILOT_FS_MAX_DEPTH 64U

#define BFPILOT_MAX_SHORTCUTS 32

#ifndef BFPILOT_ENABLE_INTEGRATED_ARCHIVE
#define BFPILOT_ENABLE_INTEGRATED_ARCHIVE 0
#endif

#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
#define BFPILOT_ARCHIVE_DIR BFPILOT_ARCHIVE_INTEGRATED_DIR
#else
#define BFPILOT_ARCHIVE_DIR BFPILOT_ARCHIVE_STANDALONE_DIR
#endif
#define BFPILOT_ARCHIVE_JOB BFPILOT_ARCHIVE_DIR "/job.ini"
#define BFPILOT_ARCHIVE_JOB_TMP BFPILOT_ARCHIVE_DIR "/job.tmp"
#define BFPILOT_ARCHIVE_STATUS BFPILOT_ARCHIVE_DIR "/status.json"
#define BFPILOT_ARCHIVE_STATUS_TMP BFPILOT_ARCHIVE_DIR "/status.tmp"

static void
apply_fchmod_0777(int fd) {
  (void)fchmod(fd, 0777);
}

#define BFPILOT_ARCHIVE_DEFAULT_NICE 4
#define BFPILOT_ARCHIVE_MIN_NICE -20
#define BFPILOT_ARCHIVE_MAX_NICE 20

typedef struct json_buf {
  char  *data;
  size_t len;
  size_t cap;
} json_buf_t;


static int
json_grow(json_buf_t *b, size_t add) {
  if(b->len + add + 1 <= b->cap) return 0;
  size_t next = b->cap ? b->cap : 1024;
  while(next < b->len + add + 1) next *= 2;
  char *p = realloc(b->data, next);
  if(!p) return -1;
  b->data = p;
  b->cap = next;
  return 0;
}


static int
json_append(json_buf_t *b, const char *s) {
  size_t n = strlen(s);
  if(json_grow(b, n) != 0) return -1;
  memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = 0;
  return 0;
}


static int
json_appendf(json_buf_t *b, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  va_list cp;
  va_copy(cp, ap);
  int n = vsnprintf(NULL, 0, fmt, cp);
  va_end(cp);
  if(n < 0) {
    va_end(ap);
    return -1;
  }
  if(json_grow(b, (size_t)n) != 0) {
    va_end(ap);
    return -1;
  }
  vsnprintf(b->data + b->len, b->cap - b->len, fmt, ap);
  va_end(ap);
  b->len += (size_t)n;
  return 0;
}


static int
json_string(json_buf_t *b, const char *s) {
  if(json_append(b, "\"") != 0) return -1;
  for(const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
    switch(*p) {
    case '\\': if(json_append(b, "\\\\") != 0) return -1; break;
    case '"':  if(json_append(b, "\\\"") != 0) return -1; break;
    case '\b': if(json_append(b, "\\b") != 0) return -1; break;
    case '\f': if(json_append(b, "\\f") != 0) return -1; break;
    case '\n': if(json_append(b, "\\n") != 0) return -1; break;
    case '\r': if(json_append(b, "\\r") != 0) return -1; break;
    case '\t': if(json_append(b, "\\t") != 0) return -1; break;
    default:
      if(*p < 0x20) {
        if(json_appendf(b, "\\u%04x", *p) != 0) return -1;
      } else if(*p >= 0x80) {
        size_t utf8_length = bfpilot_utf8_sequence_length(p);
        if(utf8_length > 0) {
          if(json_grow(b, utf8_length) != 0) return -1;
          memcpy(b->data + b->len, p, utf8_length);
          b->len += utf8_length;
          b->data[b->len] = 0;
          p += utf8_length - 1;
        } else if(json_appendf(b, "\\udb80\\udc%02x", *p) != 0) {
          return -1;
        }
      } else {
        if(json_grow(b, 1) != 0) return -1;
        b->data[b->len++] = (char)*p;
        b->data[b->len] = 0;
      }
      break;
    }
  }
  return json_append(b, "\"");
}


static int
serve_owned(const http_request_t *req, int status, char *data, size_t size) {
  int rc = websrv_send(req->fd, status, "application/json", data, size);
  free(data);
  return rc;
}


static int
serve_error(const http_request_t *req, int status, const char *msg) {
  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":false,\"error\":") != 0 ||
     json_string(&b, msg ? msg : "error") != 0 ||
     json_append(&b, "}") != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, status, b.data, b.len);
}

#include "upload_receipts.inc"

static int write_all_fd(int fd, const void *data, size_t size);
static int check_free_space_for_bytes(const char *path, unsigned long long required,
                                      unsigned long long *available_out);
static void drain_body(int fd, size_t already_read, size_t content_size);
static int upload_segment_safe(const char *seg);


static int
path_is_safe(const char *p) {
  return bfpilot_path_is_safe(p);
}

/* Resolve path; on ENOENT try case-insensitive segments (#8). */
static int
path_for_list(const char *in, char *out, size_t out_sz) {
  struct stat st;
  if(!bfpilot_path_is_safe(in)) return -EINVAL;
  if(bfpilot_io_network_path(in)) return -ENOTSUP;
  if(lstat(in, &st) == 0) {
    if(strlen(in) >= out_sz) return -ENAMETOOLONG;
    memcpy(out, in, strlen(in) + 1);
    return 0;
  }
  return bfpilot_path_resolve_ci(in, out, out_sz);
}


static int
mkdirs(const char *path) {
  return bfpilot_path_mkdirs_shared(path);
}


static void
ensure_bfpilot_dir(void) {
  (void)mkdir(BFPILOT_DATA_ROOT, 0755);
  (void)mkdir(BFPILOT_DATA_DIR, 0755);
}


static int
join_path_checked(char *out, size_t out_sz, const char *dir,
                  const char *name) {
  size_t n = strlen(dir);
  int written = snprintf(out, out_sz, "%s%s%s", dir,
                         (n > 1 && dir[n - 1] != '/') ? "/" : "", name);
  if(written < 0 || (size_t)written >= out_sz) {
    errno = ENAMETOOLONG;
    return -1;
  }
  return 0;
}


static const char *
path_basename(const char *path) {
  const char *base = strrchr(path ? path : "", '/');
  return base && base[1] ? base + 1 : path;
}


static const char *
safe_basename_label(const char *path) {
  const char *base = path_basename(path);
  return base && base[0] ? base : path;
}


static int
path_is_same_or_child(const char *base, const char *path) {
  size_t n = strlen(base);
  while(n > 1 && base[n - 1] == '/') n--;
  return strncmp(base, path, n) == 0 && (path[n] == 0 || path[n] == '/');
}


static int
path_has_dotdot_segment(const char *path) {
  const char *p = path ? path : "";
  while(*p) {
    while(*p == '/') p++;
    const char *start = p;
    while(*p && *p != '/') p++;
    if((size_t)(p - start) == 2 && start[0] == '.' && start[1] == '.') {
      return 1;
    }
  }
  return 0;
}


static int
path_starts_with_root(const char *path, const char *root) {
  size_t n = strlen(root);
  return strncmp(path, root, n) == 0 && (path[n] == 0 || path[n] == '/');
}


static const char archive_outside[] =
  "Archives can be extracted in /data and on USB or extended drives. Copy the archive there first.";
static int
archive_path_allowed(const char *path) {
  if(!path_is_safe(path) || path_has_dotdot_segment(path)) return 0;
  if(path_starts_with_root(path, "/data")) return 1;
  for(int i = 0; i < 8; i++) {
    char root[32];
    snprintf(root, sizeof(root), "/mnt/usb%d", i);
    if(path_starts_with_root(path, root)) return 1;
    snprintf(root, sizeof(root), "/mnt/ext%d", i);
    if(path_starts_with_root(path, root)) return 1;
  }
  return 0;
}


static int
config_value_safe(const char *value, int allow_empty) {
  if(!value || (!allow_empty && !*value)) return 0;
  for(const unsigned char *p = (const unsigned char *)value; *p; p++) {
    if(*p < 0x20 || *p == 0x7f) return 0;
  }
  return 1;
}


#include "entry_stamp.h"
static atomic_ulong job_sequence;

struct job_state {
  pthread_mutex_t lock;
  atomic_int      busy;
  atomic_int      cancel;
  atomic_int      total_known;
  atomic_long     total_bytes;
  atomic_long     copied_bytes;
  atomic_int      total_files;
  atomic_int      done_files;
  atomic_int      failed_files;
  atomic_long     elapsed_ms;
  atomic_long     read_bytes;
  atomic_long     written_bytes;
  atomic_int      last_errno;
  atomic_int      last_rc;
  /* A batch keeps the job busy until its last item. */
  atomic_int      batch_running;
  atomic_int      batch_index;
  atomic_int      batch_total;
  /* Full size of a running copy, once counted. No files means not known. */
  atomic_long     plan_bytes;
  atomic_int      plan_files;
  atomic_int      pipeline_files;
  atomic_int      serial_files;
  atomic_int      writeback_syncs;
  char            current[1024];
  char            source[1024];
  char            destination[1024];
  char            verb[16];
  char            error[256];
  unsigned long   source_dev;
  unsigned long   destination_dev;
  time_t          started_at;
  time_t          ended_at;
  long            started_ms;
  long            window_sample_ms;
  long            window_sample_bytes;
  double          last_instant_bps;
};


static atomic_int g_du_cancel;

static struct job_state g_job = {
  .lock = PTHREAD_MUTEX_INITIALIZER,
};

struct upload_state {
  pthread_mutex_t lock;
  long            elapsed_ms;
  unsigned long   bytes;
  unsigned long   bytes_received;
  unsigned long   declared_bytes;
  unsigned long   destination_dev;
  int             error_code;
  long            recv_ms;
  long            write_ms;
  long            sync_ms;
  unsigned int    sync_count;
  int             buffer_aligned;
  char            upload_id[UPLOAD_ID_LENGTH + 1];
  char            path[1024];
};

static struct upload_state g_upload = {
  .lock = PTHREAD_MUTEX_INITIALIZER,
};

/* Serializes optimistic-version checks with atomic text replacements. */
static pthread_mutex_t g_text_lock = PTHREAD_MUTEX_INITIALIZER;

struct download_request_state {
  pthread_mutex_t lock;
  char          **paths;
  size_t          path_count;
  unsigned long   id;
  unsigned long   next_id;
  int             started;
  time_t          prepared_at;
};

static struct download_request_state g_download = {
  .lock = PTHREAD_MUTEX_INITIALIZER,
  .next_id = 1,
};

static void download_free_paths(char **paths, size_t count);

atomic_int g_archive_busy = 0;
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
extern int g_archive_cancel;
#else
/* Defined here when archive objects are not linked (ENABLE_ARCHIVE=0). */
int g_archive_cancel = 0;
#endif


int
transfer_archive_busy(void) {
  return atomic_load(&g_archive_busy) != 0
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
      || bfpilot_archive_batch_busy()
#endif
      ;
}


int
transfer_job_busy(void) {
  return atomic_load(&g_job.busy) != 0 || transfer_archive_busy();
}


static long
monotonic_ms(void) {
  struct timespec ts;
  if(clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
  return (long)ts.tv_sec * 1000L + (long)(ts.tv_nsec / 1000000L);
}

/* Publish the path as one update, even when the worker and planner overlap. */
static void
job_set_current(const char *path) {
  size_t length = path ? strnlen(path, sizeof(g_job.current) - 1) : 0;
  pthread_mutex_lock(&g_job.lock);
  if(length) memcpy(g_job.current, path, length);
  g_job.current[length] = 0;
  pthread_mutex_unlock(&g_job.lock);
}

/* Report the first failure even if cleanup also fails. Caller holds g_job.lock. */
static void job_error_locked(const char *message) {
  if(!message || g_job.error[0]) return;
  size_t length = strnlen(message, sizeof(g_job.error) - 1);
  memcpy(g_job.error, message, length);
  g_job.error[length] = 0;
}

static void
job_set_error(const char *fmt, ...) {
  int cause = errno;
  char message[sizeof(g_job.error)];
  va_list args;
  va_start(args, fmt);
  int length = vsnprintf(message, sizeof(message), fmt, args);
  va_end(args);
  pthread_mutex_lock(&g_job.lock);
  job_error_locked(length < 0 ? "failed" : message);
  pthread_mutex_unlock(&g_job.lock);
  errno = cause;
}


static int
job_cancelled(void) {
  return atomic_load(&g_job.cancel);
}


static void job_reset(const char *verb, int first);

static int
job_begin(const char *verb) {
  if(transfer_archive_busy()) return 0;
  int expected = 0;
  if(!atomic_compare_exchange_strong(&g_job.busy, &expected, 1)) return 0;
  /* Close the race with archive_prepare claiming its own busy flag. */
  if(transfer_archive_busy()) {
    atomic_store(&g_job.busy, 0);
    return 0;
  }
  atomic_store(&g_du_cancel, 1);
  job_reset(verb, 1);
  return 1;
}


/* Clears the counters for a new job or the next item of a batch. A cancel
 * request stays. */
static void
job_reset(const char *verb, int first) {
  pthread_mutex_lock(&g_job.lock);
  if(first) {
    atomic_store(&g_job.cancel, 0);
    atomic_store(&g_job.batch_index, 0);
    atomic_store(&g_job.batch_total, 0);
    atomic_fetch_add(&job_sequence, 1);
  }
  /* A status request can arrive before the copy worker inspects its source. */
  atomic_store(&g_job.total_known, strcmp(verb, "copy") != 0 && strcmp(verb, "move") != 0);
  /* The status snapshot shares this lock. Reset only per-item measurements,
   * so cancelling a batch also stops items that have not started yet. */
  atomic_store_explicit(&g_job.plan_files, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.plan_bytes, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.total_files, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.total_bytes, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.done_files, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.copied_bytes, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.failed_files, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.last_errno, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.read_bytes, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.written_bytes, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.pipeline_files, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.serial_files, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.writeback_syncs, 0, memory_order_relaxed);
  atomic_store_explicit(&g_job.elapsed_ms, 0, memory_order_relaxed);
  g_job.current[0] = 0;
  g_job.source[0] = 0;
  g_job.destination[0] = 0;
  g_job.error[0] = 0;
  g_job.source_dev = 0;
  g_job.destination_dev = 0;
  snprintf(g_job.verb, sizeof(g_job.verb), "%s", verb);
  g_job.started_at = time(NULL);
  g_job.ended_at = 0;
  g_job.started_ms = monotonic_ms();
  g_job.window_sample_ms = g_job.started_ms;
  g_job.window_sample_bytes = 0;
  g_job.last_instant_bps = 0.0;
  pthread_mutex_unlock(&g_job.lock);
}


/* PS5 notification for work that runs on the console by itself. Uploads and
 * downloads have the sending or receiving device in front of the user. */
static void
job_notice(const char *verb, int rc, const char *detail, long elapsed_ms) {
  const char *what = !strcmp(verb, "copy") ? "Copy" : !strcmp(verb, "move") ? "Move" :
      !strcmp(verb, "delete") ? "Delete" : NULL;
  if(!what) return;
  char title[48];
  snprintf(title, sizeof(title), "%s %s", what, rc ? "failed" : "finished");
  bfpilot_notify_job(title, detail, elapsed_ms);
}


static void
job_end(int rc, const char *err) {
  int saved_errno = errno;
  pthread_mutex_lock(&g_job.lock);
  g_job.ended_at = time(NULL);
  if(rc == 0) atomic_store(&g_job.total_known, 1);
  long ended_ms = monotonic_ms();
  atomic_store(&g_job.elapsed_ms,
               ended_ms > g_job.started_ms ? ended_ms - g_job.started_ms : 0);
  atomic_store(&g_job.last_errno, rc == 0 ? 0 : saved_errno);
  if(rc) job_error_locked(err);
  pthread_mutex_unlock(&g_job.lock);
  long elapsed_ms = atomic_load(&g_job.elapsed_ms);
  long written = atomic_load(&g_job.written_bytes);
  double mbps = elapsed_ms > 0 ?
      ((double)written * 1000.0 / (double)elapsed_ms) / (1024.0 * 1024.0) : 0.0;
  bfpilot_log("transfer job end verb=%s rc=%d errno=%d bytes_read=%ld "
              "bytes_written=%ld elapsed_ms=%ld average_mbps=%.2f "
              "src_dev=%lu dst_dev=%lu current=%s error=%s",
              g_job.verb, rc, atomic_load(&g_job.last_errno),
              atomic_load(&g_job.read_bytes), written, elapsed_ms, mbps,
              g_job.source_dev, g_job.destination_dev, g_job.current,
              g_job.error);
  atomic_store(&g_job.last_rc, rc);
  if(atomic_load(&g_job.batch_running)) return; /* the batch reports once */
  char verb[sizeof(g_job.verb)], name[256];
  int cancelled = atomic_load(&g_job.cancel);
  snprintf(verb, sizeof(verb), "%s", g_job.verb);
  snprintf(name, sizeof(name), "%s", rc ? g_job.error : path_basename(g_job.source));
  atomic_store(&g_job.busy, 0);
  if(!cancelled) job_notice(verb, rc, name, elapsed_ms);
}


static int
download_expire_pending(void) {
  char **paths = NULL;
  size_t count = 0;
  time_t now = time(NULL);

  pthread_mutex_lock(&g_download.lock);
  if(g_download.paths && !g_download.started &&
     g_download.prepared_at > 0 && now >= g_download.prepared_at &&
     now - g_download.prepared_at >= BFPILOT_DOWNLOAD_PREPARE_TTL) {
    paths = g_download.paths;
    count = g_download.path_count;
    g_download.paths = NULL;
    g_download.path_count = 0;
    g_download.id = 0;
    g_download.prepared_at = 0;
  }
  pthread_mutex_unlock(&g_download.lock);
  if(!paths) return 0;

  download_free_paths(paths, count);
  errno = ETIMEDOUT;
  job_end(-1, "download was not started within 120 seconds");
  return 1;
}


struct size_context { long *items, *bytes; int count_dirs; };
static int walk_job_cancelled(void *context) {
  (void)context;
  return job_cancelled();
}
static int size_entry(const char *path, const char *relative,
                       const struct stat *st, void *context) {
  (void)relative;
  struct size_context *scan = context;
  job_set_current(path);
  if(S_ISREG(st->st_mode) || scan->count_dirs) {
    if(*scan->items == INT_MAX || st->st_size > LONG_MAX - *scan->bytes)
      return -EOVERFLOW;
    (*scan->items)++;
    if(st->st_size > 0) *scan->bytes += (long)st->st_size;
  }
  atomic_store(&g_job.total_files, (int)*scan->items);
  atomic_store(&g_job.total_bytes, *scan->bytes);
  return 0;
}
static int size_walker(const char *path, dev_t root_dev, long *items,
                        long *bytes, int count_dirs) {
  struct size_context scan = {items, bytes, count_dirs};
  int rc = bfpilot_tree_walk(path, root_dev, size_entry, walk_job_cancelled, &scan);
  if(rc != 0) errno = -rc;
  return rc == 0 ? 0 : -1;
}

static void *
alloc_aligned_io_buffer(size_t size, int *aligned_out) {
  if(aligned_out) *aligned_out = 0;
  if(!size) return NULL;
  void *buffer = NULL;
  if(posix_memalign(&buffer, BFPILOT_IO_ALIGNMENT, size) == 0) {
    if(aligned_out) *aligned_out = 1;
    return buffer;
  }
  return malloc(size);
}

static void
free_aligned_io_buffer(void *ptr, size_t size, int aligned) {
  (void)size;
  (void)aligned;
  free(ptr);
}


#include "exfat_output.h"

struct copy_pipeline {
  struct exfat_output exfat;
  pthread_mutex_t lock;
  pthread_cond_t  ready;
  pthread_cond_t  empty;
  int             out;
  const char     *dst;
  unsigned char  *buffers[2];
  size_t          lengths[2];
  int             slots_ready[2];
  int             eof[2];
  int             shutdown;
  int             writer_errno;
  int             is_mmap[2];
};


static void
copy_pipeline_fail(struct copy_pipeline *pipe, int slot, int error_code,
                   const char *operation) {
  int saved_errno = error_code ? error_code : EIO;
  job_set_error("%s(%s): %s", operation, pipe->dst,
                strerror(saved_errno));
  pthread_mutex_lock(&pipe->lock);
  if(!pipe->writer_errno) pipe->writer_errno = saved_errno;
  pipe->slots_ready[slot] = 0;
  pthread_cond_broadcast(&pipe->empty);
  pthread_cond_broadcast(&pipe->ready);
  pthread_mutex_unlock(&pipe->lock);
}


static void *
copy_pipeline_writer(void *arg) {
  struct copy_pipeline *pipe = arg;
  int slot = 0;

  for(;;) {
    pthread_mutex_lock(&pipe->lock);
    while(!pipe->slots_ready[slot] && !pipe->shutdown) {
      pthread_cond_wait(&pipe->ready, &pipe->lock);
    }
    if(pipe->shutdown) {
      pthread_mutex_unlock(&pipe->lock);
      return NULL;
    }
    size_t length = pipe->lengths[slot];
    int eof = pipe->eof[slot];
    pthread_mutex_unlock(&pipe->lock);

    size_t written = 0;
    while(written < length) {
      ssize_t n = write(pipe->out, pipe->buffers[slot] + written,
                        length - written);
      if(n < 0) {
        if(errno == EINTR) continue;
        copy_pipeline_fail(pipe, slot, errno, "write");
        return NULL;
      }
      if(n == 0) {
        copy_pipeline_fail(pipe, slot, ENOSPC, "write");
        return NULL;
      }
      if(exfat_output_advance(&pipe->exfat, &pipe->out, (size_t)n)) {
        copy_pipeline_fail(pipe, slot, errno, "refresh exFAT output");
        return NULL;
      }
      written += (size_t)n;
      atomic_fetch_add(&g_job.copied_bytes, (long)n);
      atomic_fetch_add(&g_job.written_bytes, (long)n);
    }

    pthread_mutex_lock(&pipe->lock);
    pipe->slots_ready[slot] = 0;
    pthread_cond_signal(&pipe->empty);
    pthread_mutex_unlock(&pipe->lock);
    if(eof) return NULL;
    slot = 1 - slot;
  }
}


/*
 * Read and write large files concurrently with exactly two fixed-size slots.
 * Returns 1 only when the optional pipeline cannot be initialized; callers
 * then use the serial path without losing the copy operation.
 */
static int
copy_file_pipelined(int in, int *out, const char *src, const char *dst,
                    unsigned long long expected_size) {
  struct copy_pipeline pipe;
  memset(&pipe, 0, sizeof(pipe));
  pipe.out = *out;
  exfat_output_init(&pipe.exfat, dst, expected_size);
  pipe.dst = dst;

  if(pthread_mutex_init(&pipe.lock, NULL) != 0) return 1;
  if(pthread_cond_init(&pipe.ready, NULL) != 0) {
    pthread_mutex_destroy(&pipe.lock);
    return 1;
  }
  if(pthread_cond_init(&pipe.empty, NULL) != 0) {
    pthread_cond_destroy(&pipe.ready);
    pthread_mutex_destroy(&pipe.lock);
    return 1;
  }

  pipe.buffers[0] = alloc_aligned_io_buffer(COPY_BUF_SIZE, &pipe.is_mmap[0]);
  pipe.buffers[1] = alloc_aligned_io_buffer(COPY_BUF_SIZE, &pipe.is_mmap[1]);
  if(!pipe.buffers[0] || !pipe.buffers[1]) {
    free_aligned_io_buffer(pipe.buffers[0], COPY_BUF_SIZE, pipe.is_mmap[0]);
    free_aligned_io_buffer(pipe.buffers[1], COPY_BUF_SIZE, pipe.is_mmap[1]);
    pthread_cond_destroy(&pipe.empty);
    pthread_cond_destroy(&pipe.ready);
    pthread_mutex_destroy(&pipe.lock);
    return 1;
  }

  pthread_t writer;
  if(pthread_create(&writer, NULL, copy_pipeline_writer, &pipe) != 0) {
    free_aligned_io_buffer(pipe.buffers[0], COPY_BUF_SIZE, pipe.is_mmap[0]);
    free_aligned_io_buffer(pipe.buffers[1], COPY_BUF_SIZE, pipe.is_mmap[1]);
    pthread_cond_destroy(&pipe.empty);
    pthread_cond_destroy(&pipe.ready);
    pthread_mutex_destroy(&pipe.lock);
    return 1;
  }
  atomic_fetch_add(&g_job.pipeline_files, 1);
  bfpilot_log("copy pipeline start src=%s dst=%s size=%llu slot=%u mmap=%d",
              src, dst, expected_size, (unsigned int)COPY_BUF_SIZE,
              pipe.is_mmap[0] && pipe.is_mmap[1]);

  int rc = 0;
  int saved_errno = 0;
  int slot = 0;
  unsigned long long remaining = expected_size;
  while(remaining > 0 && !job_cancelled()) {
    pthread_mutex_lock(&pipe.lock);
    while(pipe.slots_ready[slot] && !pipe.writer_errno) {
      pthread_cond_wait(&pipe.empty, &pipe.lock);
    }
    if(pipe.writer_errno) {
      saved_errno = pipe.writer_errno;
      pthread_mutex_unlock(&pipe.lock);
      rc = -1;
      break;
    }
    pthread_mutex_unlock(&pipe.lock);

    size_t want = remaining < COPY_BUF_SIZE ? (size_t)remaining : COPY_BUF_SIZE;
    ssize_t n = read(in, pipe.buffers[slot], want);
    if(n < 0) {
      if(errno == EINTR) continue;
      saved_errno = errno;
      job_set_error("read(%s): %s", src, strerror(saved_errno));
      rc = -1;
      break;
    }
    if(n == 0) {
      saved_errno = EIO;
      job_set_error("read(%s): source became shorter during copy", src);
      rc = -1;
      break;
    }
    atomic_fetch_add(&g_job.read_bytes, (long)n);
    remaining -= (unsigned long long)n;
#ifdef POSIX_FADV_DONTNEED
    (void)posix_fadvise(in, (off_t)(expected_size - remaining - n), (off_t)n,
                        POSIX_FADV_DONTNEED);
#endif

    pthread_mutex_lock(&pipe.lock);
    if(pipe.writer_errno) {
      saved_errno = pipe.writer_errno;
      pthread_mutex_unlock(&pipe.lock);
      rc = -1;
      break;
    }
    pipe.lengths[slot] = (size_t)n;
    pipe.slots_ready[slot] = 1;
    pthread_cond_signal(&pipe.ready);
    pthread_mutex_unlock(&pipe.lock);
    slot = 1 - slot;
  }

  if(job_cancelled() && rc == 0) {
    saved_errno = ECANCELED;
    rc = -1;
  }

  if(rc == 0) {
    pthread_mutex_lock(&pipe.lock);
    while(pipe.slots_ready[slot] && !pipe.writer_errno) {
      pthread_cond_wait(&pipe.empty, &pipe.lock);
    }
    if(pipe.writer_errno) {
      saved_errno = pipe.writer_errno;
      rc = -1;
    } else {
      pipe.lengths[slot] = 0;
      pipe.eof[slot] = 1;
      pipe.slots_ready[slot] = 1;
      pthread_cond_signal(&pipe.ready);
    }
    pthread_mutex_unlock(&pipe.lock);
  }

  if(rc != 0) {
    pthread_mutex_lock(&pipe.lock);
    pipe.shutdown = 1;
    pthread_cond_broadcast(&pipe.ready);
    pthread_cond_broadcast(&pipe.empty);
    pthread_mutex_unlock(&pipe.lock);
  }
  pthread_join(writer, NULL);
  *out = pipe.out;
  if(rc == 0 && pipe.writer_errno) {
    saved_errno = pipe.writer_errno;
    rc = -1;
  }

  free_aligned_io_buffer(pipe.buffers[0], COPY_BUF_SIZE, pipe.is_mmap[0]);
  free_aligned_io_buffer(pipe.buffers[1], COPY_BUF_SIZE, pipe.is_mmap[1]);
  pthread_cond_destroy(&pipe.empty);
  pthread_cond_destroy(&pipe.ready);
  pthread_mutex_destroy(&pipe.lock);
  if(rc != 0) errno = saved_errno ? saved_errno : EIO;
  return rc;
}


static int
copy_file_serial(int in, int *out, const char *src, const char *dst,
                 unsigned long long expected_size) {
  struct exfat_output exfat;
  exfat_output_init(&exfat, dst, expected_size);
  if(expected_size == 0) {
    atomic_fetch_add(&g_job.serial_files, 1);
    return 0;
  }
  size_t buf_size = expected_size < COPY_BUF_SIZE ? (size_t)expected_size : COPY_BUF_SIZE;
  if(buf_size < 64 * 1024) buf_size = 64 * 1024;
  int is_mmap = 0;
  void *buffer = alloc_aligned_io_buffer(buf_size, &is_mmap);
  if(!buffer) {
    errno = ENOMEM;
    return -1;
  }
  atomic_fetch_add(&g_job.serial_files, 1);
  /* One line per small file costs a disk write each and pushes older, more
   * useful lines out of the log. Errors name their file themselves. */
  if(expected_size >= 16ULL * 1024 * 1024)
    bfpilot_log("copy serial start src=%s dst=%s size=%llu buf=%u mmap=%d",
                src, dst, expected_size, (unsigned int)buf_size, is_mmap);

  int rc = 0;
  int saved_errno = 0;
  unsigned long long remaining = expected_size;
  while(remaining > 0 && !job_cancelled()) {
    size_t want = remaining < buf_size ? (size_t)remaining : buf_size;
    ssize_t n = read(in, buffer, want);
    if(n < 0) {
      if(errno == EINTR) continue;
      saved_errno = errno;
      job_set_error("read(%s): %s", src, strerror(saved_errno));
      rc = -1;
      break;
    }
    if(n == 0) {
      saved_errno = EIO;
      job_set_error("read(%s): source became shorter during copy", src);
      rc = -1;
      break;
    }
    atomic_fetch_add(&g_job.read_bytes, (long)n);
    remaining -= (unsigned long long)n;

    unsigned char *cursor = buffer;
    size_t left = (size_t)n;
    while(left > 0) {
      ssize_t written = write(*out, cursor, left);
      if(written < 0) {
        if(errno == EINTR) continue;
        saved_errno = errno;
        job_set_error("write(%s): %s", dst, strerror(saved_errno));
        rc = -1;
        break;
      }
      if(written == 0) {
        saved_errno = ENOSPC;
        job_set_error("write(%s): no space or short write", dst);
        rc = -1;
        break;
      }
      if(exfat_output_advance(&exfat, out, (size_t)written)) {
        saved_errno = errno;
        job_set_error("refresh exFAT output(%s): %s", dst, strerror(saved_errno));
        rc = -1;
        break;
      }
      cursor += written;
      left -= (size_t)written;
      atomic_fetch_add(&g_job.copied_bytes, (long)written);
      atomic_fetch_add(&g_job.written_bytes, (long)written);
    }
    if(rc != 0) break;
#ifdef POSIX_FADV_DONTNEED
    (void)posix_fadvise(in, (off_t)(expected_size - remaining - n), (off_t)n,
                        POSIX_FADV_DONTNEED);
#endif
  }
  if(job_cancelled() && rc == 0) {
    saved_errno = ECANCELED;
    rc = -1;
  }
  free_aligned_io_buffer(buffer, buf_size, is_mmap);
  if(rc != 0) errno = saved_errno ? saved_errno : EIO;
  return rc;
}


#define BFPILOT_INTERNAL_ROOT "/data"
/* Reserve a new, empty output on the internal SSD (posix_fallocate returns
 * ENOSYS there, native 10 Dec probe: 0x4e). Returns 1 when reserved,
 * 0 when not attempted or refused (normal writes follow), and -1 when a
 * refused reservation could not be rolled back. */
static int reserve_internal_output(int fd, unsigned long long size) {
#ifdef __PROSPERO__
  struct stat output, internal;
  if(size > (unsigned long long)INT64_MAX || fstat(fd, &output) != 0 ||
     stat(BFPILOT_INTERNAL_ROOT, &internal) != 0 ||
     output.st_dev != internal.st_dev || output.st_size != 0) return 0;
  int saved_errno = errno;
  /* The reservation is whole 64 KiB units; the write loop extends the rest. */
  off_t reserve = (off_t)(size & ~(unsigned long long)0xFFFF);
  int status = reserve > 0 ? bfpilot_platform_grow_file(fd, reserve) : -1;
  bfpilot_log("internal reserve bytes=%lld status=0x%08x", (long long)reserve, (unsigned)status);
  if(status != 0) {
    /* Never leave a partial reservation in front of the copied bytes. */
    if(reserve > 0 && ftruncate(fd, 0) != 0) return -1;
  }
  if(lseek(fd, 0, SEEK_SET) != 0) return -1;
  errno = saved_errno;
  return status == 0;
#else
  (void)fd; (void)size;
  return 0;
#endif
}

/* Share the bounded source records used for network moves. Only fallback
 * moves allocate records. Ordinary copies and same-device renames stay cheap. */
/* Some USB filesystems have fixed modes or dates. Propagate I/O errors. */
static int copy_metadata(int fd, const struct stat *source) {
  /* Use the platform's futimes export. The SDK futimens fallback can
   * return a raw error without updating errno on console. */
  struct timeval times[2] = {
    {source->st_atim.tv_sec, source->st_atim.tv_nsec / 1000},
    {source->st_mtim.tv_sec, source->st_mtim.tv_nsec / 1000}
  };
  if(fchmod(fd, source->st_mode & 0777) && errno != ENOTSUP &&
     errno != EINVAL && errno != EPERM && errno != ENOSYS) return errno;
  if(futimes(fd, times) && errno != ENOTSUP && errno != EINVAL &&
     errno != EPERM && errno != ENOSYS) return errno;
  return 0;
}

struct remote_manifest;
static int remote_identity(const struct stat *, const struct stat *, int);
static int remote_record_add(struct remote_manifest *, const char *, const struct stat *);
static const struct stat *remote_record_find(const struct remote_manifest *, const char *);
static void explain_other_case(const struct remote_manifest *, const char *);

static int
copy_file(const char *src, const char *dst, const struct stat *expected) {
  int flags = O_RDONLY;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  int in = open(src, flags);
  if(in < 0) {
    job_set_error("open(%s): %s", src, strerror(errno));
    return -1;
  }
  struct stat opened;
  int stat_rc = fstat(in, &opened);
  if(stat_rc != 0 || !S_ISREG(opened.st_mode) ||
     !remote_identity(&opened, expected, 1)) {
    int saved_errno = stat_rc != 0 ? errno : EAGAIN;
    job_set_error("source changed before copy: %s", src);
    close(in);
    errno = saved_errno;
    return -1;
  }
  int out = open(dst, O_WRONLY | O_CREAT | O_EXCL, 0777);
  if(out < 0) {
    int saved_errno = errno;
    job_set_error("open(%s): %s", dst, strerror(errno));
    close(in);
    errno = saved_errno;
    return -1;
  }


#ifdef F_RDAHEAD
  (void)fcntl(in, F_RDAHEAD, 1);
#endif
#ifdef POSIX_FADV_SEQUENTIAL
  (void)posix_fadvise(in, 0, 0, POSIX_FADV_SEQUENTIAL);
  (void)posix_fadvise(out, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif
#ifdef POSIX_FADV_NOREUSE
  (void)posix_fadvise(in, 0, 0, POSIX_FADV_NOREUSE);
#endif

  job_set_current(src);
  unsigned long long expected_size =
      expected->st_size > 0 ? (unsigned long long)expected->st_size : 0;
  int rc = 1;
  int reserved = 0;
  if(expected_size >= BFPILOT_COPY_PIPELINE_MIN_SIZE) {
    reserved = reserve_internal_output(out, expected_size);
    if(reserved < 0) {
      job_set_error("preallocate(%s): %s", dst, strerror(errno));
      rc = -1;
    }
  } else if(expected_size > 0) {
    int allocation_rc = posix_fallocate(out, 0, (off_t)expected_size);
    if(allocation_rc != 0 && allocation_rc != EOPNOTSUPP &&
       allocation_rc != ENOSYS && allocation_rc != EINVAL) {
      job_set_error("preallocate(%s): %s", dst, strerror(allocation_rc));
      errno = allocation_rc;
      rc = -1;
    }
  }
  if(rc == 1 && expected_size >= BFPILOT_COPY_PIPELINE_MIN_SIZE) {
    rc = copy_file_pipelined(in, &out, src, dst, expected_size);
  }
  if(rc == 1) {
    rc = copy_file_serial(in, &out, src, dst, expected_size);
  }

  /* A reserved file already has its final length; only the write offset shows
   * that every byte was written. */
  if(rc == 0 && reserved) {
    off_t written = lseek(out, 0, SEEK_CUR);
    if(written < 0 || (unsigned long long)written != expected_size) {
      job_set_error("short write into reserved %s", dst);
      errno = EIO;
      rc = -1;
    }
  }
  /* Do not publish a staging file while delayed storage errors can still be
   * hidden in buffered writes. Unsupported preallocation retains this gate. */
  if(rc == 0) {
    if(fsync(out) != 0) {
      job_set_error("fsync(%s): %s", dst, strerror(errno));
      rc = -1;
    } else atomic_fetch_add(&g_job.writeback_syncs, 1);
  }

  int saved_errno = errno;
  struct stat final_source;
  if(rc == 0) {
    int verify_rc = fstat(in, &final_source);
    if(verify_rc != 0 || !remote_identity(&final_source, expected, 1)) {
      saved_errno = verify_rc != 0 ? errno : EAGAIN;
      job_set_error("source changed during copy: %s", src);
      rc = -1;
    }
  }
#ifdef POSIX_FADV_DONTNEED
  (void)posix_fadvise(in, 0, 0, POSIX_FADV_DONTNEED);
#endif
  if(!rc && (saved_errno = copy_metadata(out, expected)) != 0) rc = -1;
  if(close(in) != 0 && rc == 0) {
    saved_errno = errno;
    job_set_error("close(%s): %s", src, strerror(errno));
    rc = -1;
  }
  if(close(out) != 0 && rc == 0) {
    saved_errno = errno;
    job_set_error("close(%s): %s", dst, strerror(errno));
    rc = -1;
  }
  if(rc != 0) {
    (void)unlink(dst);
    errno = saved_errno ? saved_errno : EIO;
  }
  return rc;
}


struct copy_walk_context {
  const char *destination;
  const struct stat *selected;
  struct remote_manifest *move;
};
static int copy_entry(const char *src, const char *relative,
                       const struct stat *st, void *context) {
  struct copy_walk_context *copy = context;
  if(!*relative && !remote_identity(copy->selected, st, 1)) return -EAGAIN;
  if(copy->move) {
    int rc = remote_record_add(copy->move, relative, st);
    if(rc) return rc;
  }
  char dst[1024];
  if(*relative) {
    if(join_path_checked(dst, sizeof(dst), copy->destination, relative) != 0)
      return -errno;
  } else snprintf(dst, sizeof(dst), "%s", copy->destination);
  job_set_current(src);
  if(S_ISDIR(st->st_mode)) {
    if(mkdir(dst, 0777) != 0 || chmod(dst, 0777) != 0) return -errno;
    return 0;
  }
  if(!S_ISREG(st->st_mode)) {
    job_set_error("unsupported source type: %s", src);
    return -EOPNOTSUPP;
  }
  long total = atomic_load(&g_job.total_bytes);
  if(st->st_size < 0 || st->st_size > LONG_MAX - total ||
     atomic_load(&g_job.total_files) == INT_MAX) return -EOVERFLOW;
  atomic_fetch_add(&g_job.total_files, 1);
  atomic_fetch_add(&g_job.total_bytes, (long)st->st_size);
  /* Space is checked as each file is discovered. There is no second complete
   * directory pass before the first write. The file's allocation/write/fsync
   * gates still protect against delayed ENOSPC and storage failures. */
  char parent[1024];
  snprintf(parent, sizeof(parent), "%s", dst);
  char *slash = strrchr(parent, '/');
  if(slash == parent) slash[1] = 0;
  else if(slash) *slash = 0;
  unsigned long long required = (unsigned long long)st->st_size;
  unsigned long long available;
  int space = check_free_space_for_bytes(parent, required, &available);
  if(space < 0) return -errno;
  if(space > 0) {
    job_set_error("not enough free space for copy: need %llu bytes, "
                  "available %llu bytes", required, available);
    return -ENOSPC;
  }
  if(copy_file(src, dst, st) != 0) {
    atomic_fetch_add(&g_job.failed_files, 1);
    return -errno;
  }
  atomic_fetch_add(&g_job.done_files, 1);
  return 0;
}
static int copy_recursive(const char *src, const char *dst, dev_t root_dev,
                          struct remote_manifest *move, const struct stat *selected) {
  struct copy_walk_context copy = {dst, selected, move};
  int rc = bfpilot_tree_walk(src, root_dev, copy_entry, walk_job_cancelled, &copy);
  if(rc != 0) errno = -rc;
  return rc == 0 ? 0 : -1;
}

static int published_matches(const struct remote_manifest *, const char *, const char *);
struct delete_context {
  const char *destination;
  int progress;
  const struct remote_manifest *move;
};
static int delete_entry(const char *path, const char *relative,
                         const struct stat *st, void *context) {
  struct delete_context *remove = context;
  struct stat current;
  if(lstat(path, &current) != 0) return -errno;
  if(current.st_dev != st->st_dev || current.st_ino != st->st_ino ||
     (current.st_mode & S_IFMT) != (st->st_mode & S_IFMT)) return -EAGAIN;
  if(remove->move) {
    const struct stat *original = remote_record_find(remove->move, relative);
    /* Removing children changes directory times. Require its identity and
     * rely on rmdir to refuse any newly arrived child. */
    /* Unlinking an earlier name of the same file changes its ctime. */
    if(!original || (!remote_identity(original, &current, S_ISREG(current.st_mode)) &&
       !(S_ISREG(current.st_mode) && current.st_nlink < original->st_nlink &&
         remote_identity(original, &current, 0) && original->st_size == current.st_size &&
         original->st_mtim.tv_sec == current.st_mtim.tv_sec &&
         original->st_mtim.tv_nsec == current.st_mtim.tv_nsec))) {
      job_set_error("Source changed during move. Kept %s", path);
      return -EAGAIN;
    }
  }
  if(remove->destination && !published_matches(remove->move, remove->destination, relative))
    return -EAGAIN;
  if(remove->progress) job_set_current(path);
  if((S_ISDIR(st->st_mode) ? rmdir(path) : unlink(path)) != 0) return -errno;
  if(remove->progress) {
    if(st->st_size > 0) atomic_fetch_add(&g_job.copied_bytes, (long)st->st_size);
    atomic_fetch_add(&g_job.done_files, 1);
  }
  return 0;
}
static int delete_recursive(const char *path, dev_t root_dev, int count_progress) {
  struct delete_context remove = {.progress = count_progress};
  int rc = bfpilot_tree_walk_post(path, root_dev, delete_entry,
                                 walk_job_cancelled, &remove);
  if(rc != 0) errno = -rc;
  return rc == 0 ? 0 : -1;
}
static int delete_recursive_force(const char *path) {
  struct stat st;
  if(lstat(path, &st) != 0) return errno == ENOENT ? 0 : -1;
  struct delete_context remove = {0};
  int rc = bfpilot_tree_walk_post(path, st.st_dev, delete_entry, NULL, &remove);
  if(rc != 0) errno = -rc;
  return rc == 0 ? 0 : -1;
}

/* A copy stage is private to the process that named it. The source is kept
 * until finalization, so a stage left by an exited process is never the only
 * copy of anything. Upload and extract stages are referenced by receipts and
 * recovery records and are left to those owners. */
static int remove_stale_stage(const char *path) {
  int rc = delete_recursive_force(path);
  bfpilot_log("stale copy stage %s path=%s errno=%d",
              rc == 0 ? "removed" : "kept", path, rc == 0 ? 0 : errno);
  return rc;
}
static atomic_int sweep_running;
static void *stale_stage_thread(void *began) {
  int removed = bfpilot_stage_sweep("copy", remove_stale_stage, (long)(intptr_t)began);
  if(removed < 0) bfpilot_log("stale copy stage sweep stopped errno=%d", -removed);
  else bfpilot_log("stale copy stage sweep removed=%d", removed);
  atomic_store(&sweep_running, 0);
  return NULL;
}
void transfer_recover_stale_stages(void) {
  pthread_t thread;
  pthread_attr_t attr;
  if(pthread_attr_init(&attr) != 0) return;
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  atomic_store(&sweep_running, 1);
  if(pthread_create(&thread, &attr, stale_stage_thread, (void *)(intptr_t)bfpilot_stage_seconds()) != 0) {
    atomic_store(&sweep_running, 0);
    bfpilot_log("stale copy stage sweep not started");
  }
  pthread_attr_destroy(&attr);
}

/* Check each nested target both in preflight and just before publishing. */
static int destination_state(const char *path, struct stat *now,
                             const struct remote_manifest *before) {
  const struct stat *old = remote_record_find(before, path);
  if(lstat(path, now)) {
    if(errno == ENOENT && old) errno = EAGAIN;
    return -1;
  }
  if(!old || !remote_identity(old, now, 1) || S_ISLNK(now->st_mode)) {
    if(!old) explain_other_case(before, path);
    errno = EAGAIN;
    return -1;
  }
  return 0;
}

/*
 * Validate an existing-directory merge before changing the destination. Both
 * trees must remain on the destination filesystem and directory/file type
 * conflicts are rejected up front. Symlinks are never followed.
 */
static int
validate_staged_merge_inner(const char *staged, const char *destination,
                            dev_t destination_dev, unsigned depth, const struct remote_manifest *before) {
  if(job_cancelled()) {
    errno = ECANCELED;
    return -1;
  }
  if(depth > BFPILOT_FS_MAX_DEPTH) {
    errno = ELOOP;
    return -1;
  }
  struct stat staged_st, destination_st;
  if(lstat(staged, &staged_st) != 0) return -1;
  if(staged_st.st_dev != destination_dev) {
    errno = EXDEV;
    return -1;
  }
  if(destination_state(destination, &destination_st, before) != 0) {
    return errno == ENOENT ? 0 : -1;
  }
  if(destination_st.st_dev != destination_dev) {
    errno = EXDEV;
    return -1;
  }
  if(S_ISDIR(staged_st.st_mode) != S_ISDIR(destination_st.st_mode)) {
    errno = EEXIST;
    return -1;
  }
  if(!S_ISDIR(staged_st.st_mode)) return 0;

  DIR *dir = opendir(staged);
  if(!dir) return -1;
  int rc = 0;
  int saved_errno = 0;
  struct dirent *entry;
  for(;;) {
    errno = 0;
    entry = readdir(dir);
    if(!entry) {
      if(errno != 0) {
        saved_errno = errno;
        rc = -1;
      }
      break;
    }
    if(!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
    char staged_child[1024], destination_child[1024];
    if(join_path_checked(staged_child, sizeof(staged_child), staged,
                         entry->d_name) != 0 ||
       join_path_checked(destination_child, sizeof(destination_child),
                         destination, entry->d_name) != 0 ||
       validate_staged_merge_inner(staged_child, destination_child,
                                   destination_dev, depth + 1, before) != 0) {
      saved_errno = errno;
      rc = -1;
      break;
    }
  }
  if(closedir(dir) != 0 && rc == 0) {
    saved_errno = errno;
    rc = -1;
  }
  if(rc != 0) errno = saved_errno;
  return rc;
}


static int
validate_staged_merge(const char *staged, const char *destination,
                      dev_t destination_dev, const struct remote_manifest *before) {
  return validate_staged_merge_inner(staged, destination, destination_dev, 0, before);
}


static int publish_local(const char *stage, const char *target, const struct stat *st,
                         struct remote_manifest *move, size_t root_length);

/* Move a fully-written staging tree into an existing directory. */
static int
merge_staged_tree_inner(const char *staged, const char *destination,
                        dev_t destination_dev, unsigned depth, const struct remote_manifest *before,
                        struct remote_manifest *move, size_t root_length) {
  if(depth > BFPILOT_FS_MAX_DEPTH) {
    errno = ELOOP;
    return -1;
  }
  if(job_cancelled()) {
    errno = ECANCELED;
    return -1;
  }
  struct stat staged_st, destination_st;
  if(lstat(staged, &staged_st) != 0) return -1;
  if(staged_st.st_dev != destination_dev) {
    errno = EXDEV;
    return -1;
  }
  if(destination_state(destination, &destination_st, before) != 0) {
    if(errno != ENOENT) return -1;
    return publish_local(staged, destination, &staged_st, move, root_length);
  }
  if(destination_st.st_dev != destination_dev) {
    errno = EXDEV;
    return -1;
  }

  if(!S_ISDIR(staged_st.st_mode)) {
    if(S_ISDIR(destination_st.st_mode)) {
      errno = EISDIR;
      return -1;
    }
    return publish_local(staged, destination, &staged_st, move, root_length);
  }
  if(!S_ISDIR(destination_st.st_mode)) {
    errno = ENOTDIR;
    return -1;
  }

  DIR *dir = opendir(staged);
  if(!dir) return -1;
  int rc = 0;
  int saved_errno = 0;
  struct dirent *entry;
  for(;;) {
    errno = 0;
    entry = readdir(dir);
    if(!entry) {
      if(errno != 0) {
        saved_errno = errno;
        rc = -1;
      }
      break;
    }
    if(!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
    char staged_child[1024], destination_child[1024];
    if(join_path_checked(staged_child, sizeof(staged_child), staged,
                         entry->d_name) != 0 ||
       join_path_checked(destination_child, sizeof(destination_child),
                         destination, entry->d_name) != 0 ||
       merge_staged_tree_inner(staged_child, destination_child,
                               destination_dev, depth + 1, before, move, root_length) != 0) {
      saved_errno = errno;
      rc = -1;
      break;
    }
  }
  if(closedir(dir) != 0 && rc == 0) {
    saved_errno = errno;
    rc = -1;
  }
  if(rc == 0 && rmdir(staged) != 0) {
    saved_errno = errno;
    rc = -1;
  }
  if(rc != 0) errno = saved_errno;
  return rc;
}


static int
merge_staged_tree(const char *staged, const char *destination,
                  dev_t destination_dev, const struct remote_manifest *before, struct remote_manifest *move) {
  return merge_staged_tree_inner(staged, destination, destination_dev, 0, before, move, strlen(destination));
}


struct copy_arg {
  char src[1024];
  char dst[1024];
  char revision[17];
  char expected[ENTRY_STAMP], approved[ENTRY_STAMP];
  int  ftp_publish;
  int  is_move;
  int  overwrite;
  int  resume; /* 0 normal, 1 verified resume, -1 explicit start over */
};

static int dav_revision_valid(const char *revision) {
  return strlen(revision) == 16 && strspn(revision, "0123456789abcdef") == 16;
}

#include "write_pipe.inc"
#include "copy_plan.inc"
static int approval_stamp(const char *, const struct stat *, char [ENTRY_STAMP]);
#include "remote_jobs.inc"
#include "copy_resume.inc"

/* USB drives find "SCE_SYS" for "sce_sys". Merging the two is not decided here. */
static void explain_other_case(const struct remote_manifest *before, const char *path) {
  for(size_t i = 0; i < before->count; i++) {
    if(strcasecmp(before->records[i].relative, path)) continue;
    job_set_error("The destination has the same name in other upper or lower case: %s", before->records[i].relative);
    return;
  }
}

static int snapshot_destination(const char *path, const char *relative,
                                const struct stat *st, void *opaque) {
  (void)relative;
  return remote_record_add(opaque, path, st);
}

/* Editing a file does not change the parent directory timestamp. Bind
 * folder approval to the same bounded, sorted metadata used for merging. */
static void merge_stamp(char out[ENTRY_STAMP], const struct remote_manifest *tree) {
  CSha256 digest;
  unsigned char sum[SHA256_DIGEST_SIZE];
  Sha256_Init(&digest);
  for(size_t i = 0; i < tree->count; ++i) {
    const struct remote_record *r = &tree->records[i];
    char stamp[ENTRY_STAMP];
    entry_stamp(stamp, &r->st);
    Sha256_Update(&digest, (const Byte *)r->relative, strlen(r->relative) + 1);
    Sha256_Update(&digest, (const Byte *)stamp, strlen(stamp) + 1);
  }
  Sha256_Final(&digest, sum);
  for(size_t i = 0; i < sizeof(sum); ++i) snprintf(out + 2*i, 3, "%02x", sum[i]);
}

static int approval_stamp(const char *path, const struct stat *st, char out[ENTRY_STAMP]) {
  if(!S_ISDIR(st->st_mode)) { entry_stamp(out, st); return 0; }
  struct remote_manifest tree = {0};
  int rc = bfpilot_tree_walk(path, st->st_dev, snapshot_destination, NULL, &tree);
  if(!rc) {
    qsort(tree.records, tree.count, sizeof(*tree.records), remote_record_compare);
    merge_stamp(out, &tree);
  }
  remote_manifest_free(&tree);
  return rc;
}

/* Renaming a directory leaves its children's change times intact. Only
 * refresh the change time of a file we actually renamed ourselves. */
static int publish_local(const char *stage, const char *target, const struct stat *st,
                         struct remote_manifest *move, size_t root_length) {
  if(!move || S_ISDIR(st->st_mode)) return rename(stage, target);
  const char *rel = target + root_length;
  struct remote_record key = {.relative = (char *)(*rel ? rel + 1 : rel)};
  struct remote_record *entry = bsearch(&key, move->records, move->count,
                                         sizeof(*entry), remote_record_compare);
  if(!entry) { errno = EAGAIN; return -1; }
  if(rename(stage, target)) return -1;
  struct stat now;
  if(lstat(target, &now)) return -1;
  if(now.st_dev != entry->published.device || now.st_ino != entry->published.inode) {
    errno = EAGAIN;
    return -1;
  }
  entry->published.changed = now.st_ctim;
  return 0;
}

static int remember_output(struct remote_manifest *move, const char *stage) {
  for(size_t i = 0; i < move->count; i++) {
    if(job_cancelled()) return -ECANCELED;
    struct remote_record *entry = &move->records[i];
    if(S_ISDIR(entry->st.st_mode)) continue;
    char path[1024];
    if(*entry->relative && join_path_checked(path, sizeof(path), stage, entry->relative)) return -errno;
    struct stat st;
    if(lstat(*entry->relative ? path : stage, &st)) return -errno;
    if(!S_ISREG(st.st_mode) || st.st_size != entry->st.st_size) return -EAGAIN;
    entry->published.device = st.st_dev;
    entry->published.inode = st.st_ino;
    entry->published.modified = st.st_mtim;
    entry->published.changed = st.st_ctim;
  }
  return 0;
}

static int published_matches(const struct remote_manifest *move, const char *dst, const char *relative) {
  const struct remote_record *entry = remote_record_lookup(move, relative);
  char path[1024];
  if(!entry || (*relative && join_path_checked(path, sizeof(path), dst, relative))) return 0;
  struct stat st;
  if(lstat(*relative ? path : dst, &st)) return 0;
  if(S_ISDIR(entry->st.st_mode)) return S_ISDIR(st.st_mode);
  return S_ISREG(st.st_mode) && st.st_dev == entry->published.device &&
    st.st_ino == entry->published.inode && st.st_size == entry->st.st_size &&
    st.st_mtim.tv_sec == entry->published.modified.tv_sec &&
    st.st_mtim.tv_nsec == entry->published.modified.tv_nsec &&
    st.st_ctim.tv_sec == entry->published.changed.tv_sec &&
    st.st_ctim.tv_nsec == entry->published.changed.tv_nsec;
}

/* Not every drive format supports this, so most failures only go to the log
 * and return -1. A drive that is failing, gone or full may not have kept the
 * new name: that returns the error. */
static int sync_folder(const char *path, dev_t device) {
  struct stat st;
  int fd = open(path, O_RDONLY | O_DIRECTORY);
  int error = fd < 0 || fstat(fd, &st) ? errno : 0;
  /* Unplugged: the folder is missing or belongs to another drive now. */
  if(error == ENOENT || error == ENOTDIR || (!error && st.st_dev != device)) error = ENXIO;
  if(!error && fsync(fd)) error = errno;
  if(fd >= 0) (void)close(fd);
  if(error) bfpilot_log("folder sync errno=%d path=%s", error, path);
  return bfpilot_fs_fatal(error) || error == ENXIO || error == ENODEV ||
         error == ENOSPC || error == EDQUOT || error == EROFS ? error : error ? -1 : 0;
}

/* The console shows its storage as /data and as /user/data, with a device
 * number for each. Without this, a folder could be moved onto itself. */
static const char *storage_name(const char *path) {
  struct stat data, user;
  if(strncmp(path, "/user/data", 10) || (path[10] && path[10] != '/') ||
     stat("/data", &data) || stat("/user/data", &user) || data.st_ino != user.st_ino) return path;
  return path + 5;
}

/* Every folder of a finished move holds new names, not only the top one. */
static int sync_moved_folders(const struct remote_manifest *move, const char *dst, dev_t device) {
  for(size_t i = 0; i < move->count; i++) {
    char path[1024];
    if(job_cancelled()) return ECANCELED;
    if(!S_ISDIR(move->records[i].st.st_mode)) continue;
    if(*move->records[i].relative &&
       join_path_checked(path, sizeof(path), dst, move->records[i].relative)) return errno;
    int error = sync_folder(*move->records[i].relative ? path : dst, device);
    if(error) return error > 0 ? error : 0; /* the other folders would refuse too */
  }
  return 0;
}

/* First check the whole source without deleting anything. Recheck each
 * entry at removal too, in case a writer raced the verification walk. */
static int finish_local_move(const char *src, const char *dst, dev_t dev, struct remote_manifest *move) {
  if(!move->count) return -EAGAIN;
  if(!dst) qsort(move->records, move->count, sizeof(*move->records), remote_record_compare);
  struct remote_copy verify = {.manifest = *move};
  job_set_current("Checking source before cleanup");
  int rc = bfpilot_tree_walk(src, dev, remote_verify_source, walk_job_cancelled, &verify);
  if(rc) return rc;
  if(verify.verified_count != move->count) return -EAGAIN;
  for(size_t i = 0; i < move->count; i++) {
    if(job_cancelled()) return -ECANCELED;
    if(dst && !published_matches(move, dst, move->records[i].relative)) return -EAGAIN;
  }
  struct delete_context remove = {.move = move, .destination = dst};
  return bfpilot_tree_walk_post(src, dev, delete_entry, walk_job_cancelled, &remove);
}


#ifdef BFPILOT_ENABLE_NTFS_IMAGE
static void ntfs_rebase(char *path, const char *generation);
/* Copy or move a local file or folder into a writable NTFS image. Every
 * write publishes a new image generation; later paths follow it. */
struct ntfs_import {
  struct remote_manifest *move;
  char root[1024];       /* destination entry, rebased as the image changes */
  char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1];
  int overwrite;
};

struct ntfs_file_body {
  int fd;
  uint64_t left;
  int error;
};

static ptrdiff_t ntfs_file_fill(void *context, void *out, size_t size) {
  struct ntfs_file_body *body = context;
  if(job_cancelled()) return -1;
  if(size > body->left) size = (size_t)body->left;
  ssize_t n;
  do n = read(body->fd, out, size); while(n < 0 && errno == EINTR);
  if(n <= 0) {
    body->error = n < 0 ? errno : EIO; /* source shrank or failed */
    return -2;
  }
  body->left -= (uint64_t)n;
  atomic_fetch_add(&g_job.read_bytes, (long)n);
  atomic_fetch_add(&g_job.written_bytes, (long)n);
  atomic_fetch_add(&g_job.copied_bytes, (long)n);
  return n;
}

static void ntfs_import_target(const struct ntfs_import *import, const char *relative,
                               char out[1024]) {
  snprintf(out, 1024, "%s%s%s", import->root, *relative ? "/" : "", relative);
}

static int ntfs_import_entry(const char *path, const char *relative,
                             const struct stat *st, void *context) {
  struct ntfs_import *import = context;
  if(import->move) {
    int record = remote_record_add(import->move, relative, st);
    if(record) return record;
  }
  char target[1024], next[BFPILOT_NTFS_GENERATION_LENGTH + 1] = "";
  ntfs_import_target(import, relative, target);
  if(strlen(import->root) + strlen(relative) + 2 > sizeof(target)) return -ENAMETOOLONG;
  job_set_current(path);
  struct bfntfs_entry existing;
  int found = bfpilot_ntfs_resolve(target, &existing);
  if(found && found != -ENOENT) return found;
  int rc;
  if(S_ISDIR(st->st_mode)) {
    if(!found)
      return existing.kind == BFNTFS_DIRECTORY ? 0 : -ENOTDIR;
    struct bfpilot_ntfs_mkdir_detail detail;
    rc = bfpilot_ntfs_mkdir(target, next, &detail);
  } else if(S_ISREG(st->st_mode)) {
    if(!found && (existing.kind != BFNTFS_FILE || !import->overwrite))
      return existing.kind != BFNTFS_FILE ? -EISDIR : -EEXIST;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if(fd < 0) return -errno;
    struct stat opened;
    if(fstat(fd, &opened) || !remote_identity(&opened, st, 1)) {
      close(fd);
      return -ESTALE;
    }
    struct ntfs_file_body body = {fd, (uint64_t)st->st_size, 0};
    struct bfpilot_ntfs_file_source source = {(uint64_t)st->st_size, ntfs_file_fill, &body, 0};
    const char *stage = "";
    rc = bfpilot_ntfs_upload(target, &source, next, &stage);
    if(rc && body.error) rc = -body.error; /* the writer reports fill failures as EINVAL */
    if(!rc && fstat(fd, &opened)) rc = -errno;
    if(!rc && !remote_identity(&opened, st, 1)) rc = -ESTALE;
    if(close(fd) && !rc) rc = -errno;
    if(!rc) atomic_fetch_add(&g_job.done_files, 1);
  } else {
    return -EOPNOTSUPP; /* links and special files are not copied */
  }
  if(next[0]) {
    memcpy(import->generation, next, sizeof(next));
    ntfs_rebase(import->root, next);
  }
  return rc;
}

static void *
ntfs_import_worker(struct copy_arg *a) {
  struct stat src_st;
  struct remote_manifest moved = {0};
  struct ntfs_import import = {.overwrite = a->overwrite, .move = a->is_move ? &moved : NULL};
  const char *message = NULL;
  int rc = 0;
  if(lstat(a->src, &src_st) != 0) {
    rc = -errno;
    message = "source not found";
  } else if(!S_ISREG(src_st.st_mode) && !S_ISDIR(src_st.st_mode)) {
    rc = -EOPNOTSUPP;
    message = "source type is not supported";
  } else if(join_path_checked(import.root, sizeof(import.root), a->dst, path_basename(a->src))) {
    rc = -ENAMETOOLONG;
    message = "target path too long";
  }
  if(!rc) {
    pthread_mutex_lock(&g_job.lock);
    snprintf(g_job.source, sizeof(g_job.source), "%s", a->src);
    snprintf(g_job.destination, sizeof(g_job.destination), "%s", a->dst);
    pthread_mutex_unlock(&g_job.lock);
    long items = 0, bytes = 0;
    job_set_current("Scanning folder");
    if(size_walker(a->src, src_st.st_dev, &items, &bytes, 0) != 0) {
      rc = -errno;
      message = job_cancelled() ? "cancelled" : "source scan failed";
    }
  }
  if(!rc) {
    struct bfntfs_entry existing;
    int found = bfpilot_ntfs_resolve(import.root, &existing);
    if(!found && !a->overwrite) {
      rc = -EEXIST;
      message = "destination already exists";
    } else if(!found && (existing.kind == BFNTFS_DIRECTORY) != S_ISDIR(src_st.st_mode)) {
      rc = -EISDIR;
      message = "source and destination types conflict";
    } else if(found && found != -ENOENT) {
      rc = found;
    }
  }
  if(!rc) rc = bfpilot_tree_walk(a->src, src_st.st_dev, ntfs_import_entry, walk_job_cancelled, &import);
  /* A move removes the local source only after every entry was written. */
  if(!rc && a->is_move) {
    job_set_current(a->src);
    rc = finish_local_move(a->src, NULL, src_st.st_dev, &moved);
    if(rc) message = "Copied into the NTFS image. Check the source before removing anything.";
  }
  remote_manifest_free(&moved);
  /* Report where the destination folder lives now, for the browser. */
  char folder[1024];
  snprintf(folder, sizeof(folder), "%s", a->dst);
  ntfs_rebase(folder, import.generation);
  job_set_current(folder);
  pthread_mutex_lock(&g_job.lock);
  snprintf(g_job.destination, sizeof(g_job.destination), "%s", folder);
  pthread_mutex_unlock(&g_job.lock);
  if(import.generation[0]) bfpilot_search_mark_stale("ntfs import");
  bfpilot_log("ntfs import verb=%s rc=%d src=%s dst=%s", a->is_move ? "move" : "copy",
              rc, a->src, folder);
  if(rc) errno = -rc;
  if(rc && !message)
    message = rc == -ECANCELED ? "cancelled; already written items stay in the image" :
              rc == -ENOSPC ? "NTFS image has insufficient space" :
              rc == -EBUSY ? "NTFS image is in use by a transfer or package source" :
              rc == -ESTALE ? "the NTFS image or source changed; refresh and retry" :
              rc == -EOPNOTSUPP ? "links and special files cannot be copied into NTFS images" :
              strerror(-rc);
  job_end(rc ? -1 : 0, message);
  free(a);
  return NULL;
}
#endif

/* All local worker exits release the request before publishing the result.
 * The message is a literal or was already recorded by job_set_error. */
static void *finish_local_job(void *request, int error, const char *message) {
  free(request);
  errno = error;
  job_end(error ? -1 : 0, message);
  return NULL;
}

/* USB can briefly report a missing name. Only retry when the same source
 * and parent are still present and the target is still absent. Return the
 * error directly so logging and cleanup cannot change the fallback decision. */
static int try_local_move(const struct copy_arg *a, const char *target,
                          const struct stat *source, const struct stat *parent) {
  if(job_cancelled()) return ECANCELED;
  struct stat check;
  if(lstat(a->src, &check)) return errno;
  if(!remote_identity(source, &check, 1)) return EAGAIN;
  if(*a->approved && (lstat(target, &check) || !stamp_matches(a->approved, &check))) return EAGAIN;
  if(!rename(a->src, target)) return 0;
  if(errno != ENOENT || *a->approved) return errno;
  usleep(200000);
  struct stat current;
  if(lstat(a->src, &current)) return errno;
  if(!remote_identity(source, &current, 1)) return EAGAIN;
  if(lstat(a->dst, &current)) return errno;
  if(!remote_identity(parent, &current, 0)) return EAGAIN;
  if(!lstat(target, &current)) return EEXIST;
  if(errno != ENOENT) return errno;
  if(job_cancelled()) return ECANCELED;
  bfpilot_log("transfer move: retry after verifying USB paths src=%s", a->src);
  return rename(a->src, target) ? errno : 0;
}


static void *
copy_worker(void *arg) {
  struct copy_arg *a = arg;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if(bfpilot_ntfs_path(a->dst)) return ntfs_import_worker(a);
#endif
  if(bfpilot_io_virtual_path(a->src) || bfpilot_io_virtual_path(a->dst))
    return remote_copy_worker(arg);
  struct stat src_st, dst_st, final_st;
  char final_dst[1024];
  char staging_dst[1024];
  int final_exists = 0;
  int merge_existing_dir = 0;

  bfpilot_log("transfer worker start verb=%s src=%s dst=%s",
              a->is_move ? "move" : "copy", a->src, a->dst);
  if(lstat(a->src, &src_st)) return finish_local_job(a, errno, "source not found");
  if(!stamp_matches(a->expected, &src_st))
    return finish_local_job(a, EAGAIN, "Selection changed. Refresh and try again.");
  if(S_ISDIR(src_st.st_mode) && path_is_same_or_child(storage_name(a->src), storage_name(a->dst)))
    return finish_local_job(a, EINVAL, "refusing to place a folder inside itself");
  if(!S_ISREG(src_st.st_mode) && !S_ISDIR(src_st.st_mode))
    return finish_local_job(a, EOPNOTSUPP, "source type is not supported");
  pthread_mutex_lock(&g_job.lock);
  snprintf(g_job.source, sizeof(g_job.source), "%s", a->src);
  snprintf(g_job.destination, sizeof(g_job.destination), "%s", a->dst);
  g_job.source_dev = (unsigned long)src_st.st_dev;
  pthread_mutex_unlock(&g_job.lock);

  atomic_store(&g_job.total_known, 0);
  job_set_current(a->src);

  if(bfpilot_drive_missing(a->dst))
    return finish_local_job(a, ENODEV, "The drive is not connected.");
  if(lstat(a->dst, &dst_st)) {
    if(errno != ENOENT) {
      int error = errno;
      job_set_error("target: %s", strerror(error));
      return finish_local_job(a, error, NULL);
    }
    if(mkdirs(a->dst)) {
      int error = errno;
      job_set_error("mkdir target: %s", strerror(error));
      return finish_local_job(a, error, NULL);
    }
    if(lstat(a->dst, &dst_st))
      return finish_local_job(a, errno, "Destination folder is unavailable");
  }
  if(!S_ISDIR(dst_st.st_mode))
    return finish_local_job(a, ENOTDIR, "target exists and is not a folder");
  pthread_mutex_lock(&g_job.lock);
  g_job.destination_dev = (unsigned long)dst_st.st_dev;
  pthread_mutex_unlock(&g_job.lock);

  if(join_path_checked(final_dst, sizeof(final_dst), a->dst, path_basename(a->src)))
    return finish_local_job(a, errno, "target path too long");

  /* Snapshot the target before writing. A directory merge is staged even on
   * the same drive, so type conflicts can be checked before replacement. */
  final_exists = !lstat(final_dst, &final_st);
  if(!final_exists && errno != ENOENT) {
    int error = errno;
    job_set_error("destination: %s", strerror(error));
    return finish_local_job(a, error, NULL);
  }
  if(*a->approved && (!final_exists || (!S_ISDIR(final_st.st_mode) && !stamp_matches(a->approved, &final_st))))
    return finish_local_job(a, EAGAIN, "The destination changed. Check the folder before retrying.");
  if(final_exists) {
    if(!a->overwrite) return finish_local_job(a, EEXIST, "destination already exists");
    if((src_st.st_mode & S_IFMT) != (final_st.st_mode & S_IFMT))
      return finish_local_job(a, EEXIST, "source and destination types conflict");
    merge_existing_dir = S_ISDIR(final_st.st_mode);
  }
  if(!strcmp(storage_name(a->src), storage_name(final_dst)) || (final_exists && src_st.st_ino &&
                                    remote_identity(&src_st, &final_st, 0)))
    return finish_local_job(a, EINVAL, "source and destination are the same");
  if(S_ISDIR(src_st.st_mode) && path_is_same_or_child(storage_name(a->src), storage_name(final_dst)))
    return finish_local_job(a, EINVAL, "refusing to place a folder inside itself");

  if(a->is_move && !merge_existing_dir) {
    int error = try_local_move(a, final_dst, &src_st, &dst_st);
    switch(error) {
    case 0:
      job_set_current("Moved by atomic rename");
      bfpilot_search_mark_stale("move");
      return finish_local_job(a, 0, NULL);
    case EXDEV:
      bfpilot_log("transfer move cross-device fallback src=%s final=%s", a->src, final_dst);
      break;
    case ECANCELED:
      return finish_local_job(a, error, "cancelled");
    default:
      job_set_error("rename: %s", strerror(error));
      return finish_local_job(a, error, NULL);
    }
  }

  if(bfpilot_stage_path_avoiding(a->dst, "copy",
      S_ISDIR(src_st.st_mode) ? a->src : NULL, staging_dst, sizeof(staging_dst))) {
    int error = errno;
    job_set_error("private staging: %s", strerror(error));
    return finish_local_job(a, error, NULL);
  }
  int resume = S_ISREG(src_st.st_mode) && src_st.st_size >= COPY_RESUME_MIN ? a->resume : 0;
  if(resume) {
    char partial[1024];
    snprintf(partial, sizeof(partial), "%s", staging_dst);
    int error = copy_partial_path(a->src, final_dst, partial, sizeof(partial));
    if(error) return finish_local_job(a, error, "Invalid resume path");
    if(resume < 0) {
      struct stat st;
      error = copy_partial_stat(partial, dst_st.st_dev, &st);
      if(job_cancelled()) return finish_local_job(a, ECANCELED, "cancelled");
      if(!error && unlink(partial)) error = errno;
      if(error && error != ENOENT)
        return finish_local_job(a, error, "Could not discard the saved copy");
      /* Start over still uses the verified, resumable transfer path. */
      resume = 1;
    }
    snprintf(staging_dst, sizeof(staging_dst), "%s", partial);
  }
  struct remote_manifest before = {0};
  if(merge_existing_dir) {
    int scan = bfpilot_tree_walk(final_dst, dst_st.st_dev, snapshot_destination, walk_job_cancelled, &before);
    if(scan) {
      remote_manifest_free(&before);
      return finish_local_job(a, -scan, "Cannot verify merge destination");
    }
    qsort(before.records, before.count, sizeof(*before.records), remote_record_compare);
    if(*a->approved) {
      char actual[ENTRY_STAMP];
      merge_stamp(actual, &before);
      if(strcmp(actual, a->approved)) {
        remote_manifest_free(&before);
        return finish_local_job(a, EAGAIN, "The destination changed. Check the folder before retrying.");
      }
    }
  }
  struct copy_plan plan;
  copy_plan_start(&plan, a->src, &src_st, a->dst);
  struct remote_manifest moved = {0};
  struct stat verified;
  int rc, copy_errno;
  if(resume) {
    rc = a->is_move ? remote_record_add(&moved, "", &src_st) : 0;
    copy_errno = rc ? -rc : copy_partial_file(a, staging_dst, &src_st, dst_st.st_dev, &verified);
    rc = copy_errno ? -1 : 0;
  } else {
    rc = copy_recursive(a->src, staging_dst, src_st.st_dev, a->is_move ? &moved : NULL, &src_st);
    copy_errno = rc ? (errno ? errno : EIO) : 0;
  }
  copy_plan_finish(&plan);
  if(!rc && a->is_move) {
    qsort(moved.records, moved.count, sizeof(*moved.records), remote_record_compare);
    rc = remember_output(&moved, staging_dst);
    if(rc) copy_errno = -rc;
  }
  if(rc || job_cancelled()) {
    remote_manifest_free(&before);
    int error = copy_errno ? copy_errno : ECANCELED;
    remote_manifest_free(&moved);
    if(resume) {
      job_set_error(error == EINVAL ? "Saved copy does not match. Choose Start over." :
                    error == ECANCELED ? "Cancelled. Choose Resume to continue." :
                    "Copy stopped: %s. Check the drive before resuming.", strerror(error));
      return finish_local_job(a, error, NULL);
    }
    (void)delete_recursive_force(staging_dst);
    if(error == ECANCELED && !rc) return finish_local_job(a, error, "cancelled");
    job_set_error("copy: %s", job_cancelled() ? "cancelled" : a->is_move && error == E2BIG ?
                  "This folder has too many items to move at once. Move its subfolders one by one." : strerror(error));
    return finish_local_job(a, error, NULL);
  }
  job_set_current("Finalizing destination");
  int finalize_rc;
  struct stat current;
  int exists = lstat(final_dst, &current) == 0;
  if(!exists && errno != ENOENT) {
    finalize_rc = -1;
  } else if(exists != final_exists || (exists && !remote_identity(&final_st, &current, 1))) {
    errno = EEXIST;
    finalize_rc = -1;
    job_set_error("Destination changed during copy. Kept %s", final_dst);
  } else if(merge_existing_dir) {
    finalize_rc = validate_staged_merge(staging_dst, final_dst,
                                        (dev_t)dst_st.st_dev, &before);
    if(finalize_rc == 0) {
      finalize_rc = merge_staged_tree(staging_dst, final_dst,
                                      (dev_t)dst_st.st_dev, &before, a->is_move ? &moved : NULL);
    }
  } else {
    finalize_rc = publish_local(staging_dst, final_dst, &src_st, a->is_move ? &moved : NULL, strlen(final_dst));
  }
  int finalize_error = errno;
  remote_manifest_free(&before);
  if(finalize_rc) {
    int error = finalize_error ? finalize_error : EIO;
    remote_manifest_free(&moved);
    if(!resume) (void)delete_recursive_force(staging_dst);
    job_set_error("finalize: %s", strerror(error));
    return finish_local_job(a, error, NULL);
  }
  bfpilot_log("transfer finalized staging=%s final=%s merge=%d existed=%d",
              staging_dst, final_dst, merge_existing_dir, final_exists);
  bfpilot_search_mark_stale(a->is_move ? "move" : "copy");
  if(!a->is_move) return finish_local_job(a, 0, NULL);

  if(resume && (lstat(final_dst, &current) || !remote_identity(&verified, &current, 0) ||
                current.st_size != verified.st_size || current.st_nlink != 1)) {
    remote_manifest_free(&moved);
    return finish_local_job(a, EAGAIN, "Destination changed. Original kept.");
  }
  /* The source goes next, so the new names have to survive a power loss. */
  int sync_error = sync_moved_folders(&moved, final_dst, dst_st.st_dev);
  if(!sync_error && (sync_error = sync_folder(a->dst, dst_st.st_dev)) < 0) sync_error = 0;
  if(!sync_error && (lstat(final_dst, &current) || current.st_dev != dst_st.st_dev)) sync_error = ENXIO;
  if(sync_error) {
    remote_manifest_free(&moved);
    if(sync_error == ECANCELED) return finish_local_job(a, sync_error, "cancelled");
    job_set_error("Original kept. The destination drive reported an error: %s", strerror(sync_error));
    return finish_local_job(a, sync_error, NULL);
  }

  rc = finish_local_move(a->src, final_dst, src_st.st_dev, &moved);
  remote_manifest_free(&moved);
  if(rc)
    job_set_error("Copied. Check remaining source files: %s",
                  job_cancelled() ? "cancelled" : strerror(-rc));
  else
    bfpilot_log("transfer source cleanup complete src=%s", a->src);
  return finish_local_job(a, -rc, NULL);
}


struct delete_arg {
  char expected[ENTRY_STAMP];
  char path[1024];
#ifdef BFPILOT_ENABLE_NET_READ
  bfpilot_io_t *network;
  struct stat network_entry;
#endif
};


static void *
delete_worker(void *arg) {
  struct delete_arg *a = arg;
#ifdef BFPILOT_ENABLE_NET_READ
  if(a->network) {
    struct stat current;
    int rc = job_cancelled() ? -ECANCELED : bfpilot_io_lstat(a->network, a->path, &current);
    if(!rc && !remote_identity(&a->network_entry, &current, 1)) rc = -ESTALE;
    int ftp_tree = !rc && S_ISDIR(current.st_mode) && !bfpilot_io_can_create_file(a->network);
    if(ftp_tree) {
      rc = remote_ftp_delete_tree(a->network, a->path);
    } else if(!rc) {
      atomic_store(&g_job.total_files, 1);
      job_set_current(a->path);
      rc = S_ISDIR(current.st_mode) ? remote_dav_delete_collection(a->network, a->path) :
                                    bfpilot_io_remove(a->network, a->path, 0);
      if(!rc) atomic_store(&g_job.done_files, 1);
    }
    bfpilot_io_end(a->network);
    int removed = atomic_load(&g_job.done_files);
    if (removed || rc == -EINPROGRESS) bfpilot_search_mark_stale("network delete");
    if(rc) errno = -rc;
    const char *message = rc == -EINPROGRESS ?
        "FTP delete could not be confirmed. Inspect the remaining files before retrying." :
        ftp_tree && rc == -ENOTSUP ?
        "FTP folder deletion requires a Unix-style listing without links or special files." :
        ftp_tree && rc == -ECANCELED ? "FTP folder delete cancelled. Already deleted items stay deleted." :
        ftp_tree && rc == -ESTALE ? "FTP folder changed during deletion. Refresh before retrying." :
        ftp_tree && rc == -ENOENT ? "FTP server declined removal or an item disappeared." :
        rc ? strerror(-rc) : NULL;
    job_end(rc, message);
    free(a);
    return NULL;
  }
#endif
  if(bfpilot_smb_path(a->path)) {
    bfpilot_io_t *endpoint=NULL;int rc=bfpilot_io_endpoint(a->path,&endpoint);
    if(!rc&&(!strcmp(a->path,bfpilot_io_root(endpoint))))rc=-EPERM;
    if(!rc){atomic_store(&g_job.total_known,0);rc=remote_remove_tree(endpoint,a->path,1,NULL);}
    bfpilot_io_end(endpoint);if(rc)errno=-rc;job_end(rc,rc?strerror(-rc):NULL);free(a);return NULL;
  }
  long items = 0, bytes = 0;
  struct stat root_st;
  if(lstat(a->path, &root_st)) return finish_local_job(a, errno, "source not found");
  if(!stamp_matches(a->expected, &root_st)) return finish_local_job(a, EAGAIN, "Selection changed. Refresh and try again.");
  job_set_current("Scanning folder");
  if(size_walker(a->path, root_st.st_dev, &items, &bytes, 1)) {
    int error = errno;
    job_set_error("delete scan: %s", job_cancelled() ? "cancelled" : strerror(error));
    return finish_local_job(a, error, NULL);
  }
  atomic_store(&g_job.total_files, (int)(items > 0 ? items : 1));
  atomic_store(&g_job.total_bytes, bytes);

  struct stat check_root;
  if(lstat(a->path, &check_root) || !remote_identity(&root_st, &check_root, 1))
    return finish_local_job(a, EAGAIN, "Selection changed. Refresh and try again.");
  int error = delete_recursive(a->path, root_st.st_dev, 1) ? errno : 0;
  if(error) job_set_error("delete: %s", job_cancelled() ? "cancelled" : strerror(error));
  if(!error || atomic_load(&g_job.done_files)) bfpilot_search_mark_stale("delete");
  return finish_local_job(a, error, NULL);
}


static char chmod_id[48]; /* Protected by g_job.lock. */

static int
chmod_cancelled(void *context) {
  const bfpilot_chmod_result_t *result = context;
  atomic_store(&g_job.done_files, (int)result->verified);
  return job_cancelled();
}

/* Both the original query endpoint and the form submitter use the same
 * mode checks, cancellation, readback, and partial failure reporting. */
static int
chmod_values(const http_request_t *req, const char *path,
             const char *digits, const char *flag, const char *id, const char *expected) {
  mode_t mode;
  if(strlen(digits) < 3 || bfpilot_parse_mode_octal(digits, &mode))
    return serve_error(req, 400, "bad mode (use octal like 444 or 755)");
  int recursive = !strcmp(flag, "1") || !strcasecmp(flag, "true");
  if(*flag && !recursive && strcmp(flag, "0") && strcasecmp(flag, "false"))
    return serve_error(req, 400, "invalid recursive flag");
  if(!bfpilot_path_is_safe(path) || bfpilot_io_virtual_path(path))
    return serve_error(req, 400, "invalid path");
  if(*expected) {
    struct stat st;
    if(lstat(path, &st) || !stamp_matches(expected, &st))
      return serve_error(req, 409, "Selection changed. Refresh and try again.");
  }
  if(!job_begin("chmod")) return serve_error(req, 409, "another file-manager job is running");
  job_set_current(path);
  pthread_mutex_lock(&g_job.lock);
  snprintf(chmod_id, sizeof(chmod_id), "%s", id);
  pthread_mutex_unlock(&g_job.lock);
  atomic_store(&g_job.total_known, 0);
  bfpilot_chmod_result_t result = {0};
  int rc = bfpilot_chmod_checked(path, mode, recursive, chmod_cancelled, &result, &result);
  atomic_store(&g_job.done_files, (int)result.verified);
  atomic_store(&g_job.total_files, (int)result.verified);
  if(rc) atomic_store(&g_job.failed_files, 1);
  const char *message = rc == -ECANCELED ? "Cancelled" :
      rc == -EACCES || rc == -EPERM ? "Permission denied" :
      rc == -EROFS ? "Read-only file system" :
      rc == -ENOENT ? "path not found" :
      rc == -ENOTSUP ? "This item does not support these permissions" :
      rc == -EXDEV ? "Stopped at another filesystem" :
      rc == -ELOOP ? "Folder too deep or repeated" :
      rc == -EAGAIN ? "The folder changed. Refresh and try again." :
      "chmod failed";
  pthread_mutex_lock(&g_job.lock);
  chmod_id[0] = 0;
  pthread_mutex_unlock(&g_job.lock);
  errno = -rc;
  job_end(rc, rc ? message : NULL);
  char body[384];
  if(rc) {
    snprintf(body, sizeof(body),
             "{\"ok\":false,\"error\":\"%s\",\"errno\":%d,\"verified\":%llu,\"skipped\":%llu}",
             message, -rc, result.verified, result.skipped);
    return websrv_send_text(req->fd, rc == -ENOENT ? 404 :
        rc == -EACCES || rc == -EPERM ? 403 : rc == -ECANCELED ? 409 : 500,
        "application/json", body);
  }
  snprintf(body, sizeof(body),
           "{\"ok\":true,\"path_ok\":true,\"mode\":%o,\"mode_bits\":%u,"
           "\"verified\":%llu,\"skipped\":%llu}",
           (unsigned)mode, (unsigned)mode, result.verified, result.skipped);
  return websrv_send_text(req->fd, 200, "application/json", body);
}

static int
chmod_request(const http_request_t *req) {
  char path[1024], mode[16], recursive[16] = "";
  if(!websrv_get_query_arg(req, "path", path, sizeof(path)) ||
     !websrv_get_query_arg(req, "mode", mode, sizeof(mode)))
    return serve_error(req, 400, "missing path or mode");
  websrv_get_query_arg(req, "recursive", recursive, sizeof(recursive));
  return chmod_values(req, path, mode, recursive, "", "");
}

static int
pkg_preview_path(const http_request_t *req, char *resolved, size_t capacity) {
  char path_in[1024];
  if(!websrv_get_query_arg(req, "path", path_in, sizeof(path_in)))
    return -EINVAL;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if(bfpilot_ntfs_path(path_in)) {
    if(!bfpilot_ntfs_root_length(path_in, 1))
      return -EINVAL;
  } else
#endif
  if(!path_is_safe(path_in))
    return -EINVAL;
  if(bfpilot_io_virtual_path(path_in)) {
    if(bfpilot_io_validate_virtual_path(path_in) || strlen(path_in) >= capacity)
      return -EINVAL;
    memcpy(resolved, path_in, strlen(path_in) + 1);
    return 0;
  }
  return path_for_list(path_in, resolved, capacity) ? -ENOENT : 0;
}

static int
pkg_info_request(const http_request_t *req) {
  char resolved[1024];
  int rc = pkg_preview_path(req, resolved, sizeof(resolved));
  if(rc)
    return serve_error(req, rc == -ENOENT ? 404 : 400,
                       rc == -ENOENT ? "path not found" : "missing or unsafe path");
  bfpilot_pkg_details_t details;
  rc = bfpilot_pkg_parse_details(resolved, &details);
  if(rc != 0) {
    return serve_error(req, 400, "could not read package information");
  }

  json_buf_t b = {0};
  if(json_grow(&b, 16384) != 0 ||
     json_append(&b, "{\"ok\":true") != 0 ||
     json_appendf(&b, ",\"size\":%llu", (unsigned long long)details.size) != 0 ||
     json_append(&b, ",\"content_id\":") != 0 ||
     json_string(&b, details.content_id) != 0 ||
     json_append(&b, ",\"title_id\":") != 0 ||
     json_string(&b, details.title_id) != 0 ||
     json_append(&b, ",\"title_name\":") != 0 ||
     json_string(&b, details.title_name) != 0 ||
     json_append(&b, ",\"app_ver\":") != 0 ||
     json_string(&b, details.app_ver) != 0 ||
     json_append(&b, ",\"min_fw\":") != 0 ||
     json_string(&b, details.min_fw) != 0 ||
     json_append(&b, ",\"category\":") != 0 ||
     json_string(&b, details.category) != 0 ||
     json_append(&b, ",\"platform\":") != 0 ||
     json_string(&b, details.platform) != 0 ||
     json_appendf(&b, ",\"content_type\":%u,\"content_flags\":%u,\"has_icon\":%s",
                  details.content_type, details.content_flags,
                  details.has_icon ? "true" : "false") != 0 ||
     json_append(&b, ",\"fields\":[") != 0) {
    free(b.data);
    return serve_error(req, 500, "out of memory");
  }

  for(size_t i = 0; i < details.field_count; i++) {
    if(i > 0 && json_append(&b, ",") != 0) break;
    if(json_append(&b, "{\"name\":") != 0 ||
       json_string(&b, details.fields[i].name) != 0 ||
       json_append(&b, ",\"value\":") != 0 ||
       json_string(&b, details.fields[i].value) != 0 ||
       json_append(&b, "}") != 0) break;
  }
  if(json_append(&b, "]}") != 0) {
    free(b.data);
    return serve_error(req, 500, "out of memory");
  }

  return serve_owned(req, 200, b.data, b.len);
}

static int
pkg_icon_request(const http_request_t *req) {
  char resolved[1024];
  int rc = pkg_preview_path(req, resolved, sizeof(resolved));
  if(rc)
    return serve_error(req, rc == -ENOENT ? 404 : 400,
                       rc == -ENOENT ? "path not found" : "missing or unsafe path");
  void *icon_buf = NULL;
  size_t icon_size = 0;
  rc = bfpilot_pkg_read_icon(resolved, &icon_buf, &icon_size);
  if(rc != 0 || !icon_buf || icon_size == 0) {
    return serve_error(req, 404, "package icon not found");
  }

  int send_rc = websrv_send_headers(req->fd, 200, "image/png", icon_size,
                                    "Cache-Control: public, max-age=86400\r\n");
  if(send_rc == 0) {
    send_rc = websrv_write_all(req->fd, icon_buf, icon_size);
  }
  free(icon_buf);
  return send_rc;
}

/* What the user can do about a failed network folder, in plain words. */
static const char *
net_error_text(int rc) {
  switch(-rc) {
    case EACCES: case EPERM:
      return "Access denied. Check the user name, password and share permissions.";
    case ECONNREFUSED:
      return "The server refused the connection. Check the address and that sharing is turned on.";
    case ETIMEDOUT:
      return "The server did not answer in time. Check that it is on and on this network.";
    case EHOSTUNREACH: case ENETUNREACH: case EHOSTDOWN:
      return "The server cannot be reached. Check the address, and that the server and its sharing are on.";
    case ENOENT: return "This share or folder was not found on the server.";
    case EBUSY: return "Too many network connections are in use. Wait for a transfer to finish.";
    case EIO: case ECONNRESET: case EPIPE: case ENOTCONN:
      return "The connection to the server failed. Try again.";
    default: return strerror(-rc);
  }
}


struct smb_json_entries {json_buf_t *buffer;int first,virtual_entries;};
static int smb_json_record(const bfpilot_smb_record_t *record,void *context) {
  struct smb_json_entries *list=context;json_buf_t *b=list->buffer;
  if(!list->first&&json_append(b,",")!=0)return -ENOMEM;
  list->first=0;
  if(json_append(b,"{\"id\":")!=0||json_string(b,record->id)!=0||
     json_append(b,",\"label\":")!=0||json_string(b,record->label)!=0||
     json_append(b,",\"server\":")!=0||json_string(b,record->server)!=0||
     json_append(b,",\"user\":")!=0||json_string(b,record->user)!=0||
     json_append(b,",\"domain\":")!=0||json_string(b,record->domain)!=0||
     json_appendf(b,",\"dialect\":%u,\"encrypt\":%s,\"allowUnsigned\":%s}",
                  record->dialect,record->encrypt==1?"true":"false",
                  record->encrypt==2?"true":"false")!=0)return -ENOMEM;
  return 0;
}
static int smb_records_request(const http_request_t *req) {
  json_buf_t b={0};
  if(json_append(&b,"{\"ok\":true,\"connections\":[")!=0)return -1;
  struct smb_json_entries list={&b,1,0};int rc=bfpilot_smb_records(smb_json_record,&list);
  if(rc){free(b.data);return serve_error(req,500,"cannot read SMB connections; preserve the existing configuration for inspection");}
  if(json_append(&b,"]}")!=0){free(b.data);return -1;}
  return serve_owned(req,200,b.data,b.len);
}
static int smb_json_entry(const bfpilot_smb_entry_t *entry,void *context) {
  struct smb_json_entries *list=context;json_buf_t *b=list->buffer;
  if(b->len>32U*1024U*1024U)return -E2BIG;
  if(!list->first && json_append(b,",")!=0)return -ENOMEM;
  list->first=0;
  if(json_append(b,"{\"name\":")!=0 || json_string(b,entry->name)!=0 ||
     (entry->display_name && (json_append(b,",\"displayName\":")!=0 || json_string(b,entry->display_name)!=0)) ||
     json_appendf(b,",\"dir\":%s,\"link\":%s,\"remote\":true,\"virtual\":%s,\"mode\":0,\"size\":%llu,\"mtime\":%llu}",
       entry->directory?"true":"false",entry->link?"true":"false",
       list->virtual_entries?"true":"false",
       (unsigned long long)entry->size,(unsigned long long)entry->mtime)!=0)return -ENOMEM;
  return 0;
}
static int smb_list_request(const http_request_t *req,const char *path) {
  json_buf_t b={0};
  if(json_append(&b,"{\"ok\":true,\"remote\":true,\"path\":")!=0 ||
     json_string(&b,path)!=0 || json_append(&b,",\"entries\":[")!=0){free(b.data);return -1;}
  struct smb_json_entries list={&b,1,!strcmp(path,"/smb")||!strcmp(path,"/smb/")};int rc=bfpilot_smb_list(path,smb_json_entry,&list);
  if(rc){free(b.data);return serve_error(req,rc==-EINVAL?400:rc==-ENOENT?404:rc==-EACCES?403:rc==-EBUSY?409:502,net_error_text(rc));}
  if(json_append(&b,"]}")!=0){free(b.data);return -1;}
  return serve_owned(req,200,b.data,b.len);
}

static int net_http_status(int rc) {
  if(rc == -EINVAL) return 400;
  if(rc == -EACCES) return 403;
  if(rc == -ENOENT) return 404;
  if(rc == -ENOSPC || rc == -EEXIST || rc == -EBUSY) return 409;
  return 502;
}

#ifdef BFPILOT_ENABLE_NET_READ
static int net_json_record(const bfpilot_net_record_t *record, int has_password,
                           void *context) {
  struct smb_json_entries *list = context;
  json_buf_t *b = list->buffer;
  char path[32];
  snprintf(path, sizeof(path), "/net/%s", record->id);
  if((!list->first && json_append(b, ",") != 0) ||
     json_append(b, "{\"id\":") != 0 || json_string(b, record->id) != 0 ||
     json_append(b, ",\"protocol\":") != 0 || json_string(b, record->protocol) != 0 ||
     json_append(b, ",\"label\":") != 0 || json_string(b, record->label) != 0 ||
     json_append(b, ",\"server\":") != 0 || json_string(b, record->server) != 0 ||
     json_append(b, ",\"base\":") != 0 || json_string(b, record->base) != 0 ||
     json_append(b, ",\"user\":") != 0 || json_string(b, record->user) != 0 ||
     json_append(b, ",\"path\":") != 0 || json_string(b, path) != 0 ||
     json_appendf(b, ",\"readOnly\":true,\"hasPassword\":%s}",
                  has_password ? "true" : "false") != 0)
    return -ENOMEM;
  list->first = 0;
  return 0;
}

static int net_records_request(const http_request_t *req) {
  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":true,\"connections\":[") != 0) return -1;
  struct smb_json_entries list = {&b, 1, 0};
  int rc = bfpilot_net_records(net_json_record, &list);
  if(!rc && json_append(&b, "]}") != 0) rc = -ENOMEM;
  if(rc) {
    free(b.data);
    return serve_error(req, net_http_status(rc), strerror(-rc));
  }
  return serve_owned(req, 200, b.data, b.len);
}

static int net_root_entry(const bfpilot_net_record_t *record, int has_password,
                          void *context) {
  (void)has_password;
  bfpilot_smb_entry_t entry = {.name = record->id, .display_name = record->label,
                             .directory = 1};
  return smb_json_entry(&entry, context);
}

static int net_list_request(const http_request_t *req, const char *path) {
  int rc = bfpilot_net_validate_path(path);
  if(rc) return serve_error(req, 400, "unsafe network path");
  int is_root = !strcmp(path, "/net") || !strcmp(path, "/net/");
  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":true,\"remote\":true,\"readOnly\":true,\"path\":") != 0 ||
     json_string(&b, path) != 0)
    rc = -ENOMEM;
  if(!rc && !is_root) {
    char id[17];
    memcpy(id, path + 5, sizeof(id) - 1);
    id[sizeof(id) - 1] = 0;
    bfpilot_net_record_t record;
    rc = bfpilot_net_record_get(id, &record);
    const char *dav = !rc && !strcmp(record.protocol, "webdav") ? "true" : "false";
    const int ftp = !rc && !strcmp(record.protocol, "ftp");
    if(!rc && (json_append(&b, ",\"protocol\":") != 0 ||
               json_string(&b, record.protocol) != 0 ||
               json_appendf(&b, ",\"canMkdir\":true,\"canDeleteFile\":true,\"canDeleteFolder\":%s,\"canRename\":%s,\"canUpload\":%s,\"canCopyFolder\":%s,\"canCreateText\":%s,\"canUploadUnique\":%s",
                 ftp ? "true" : dav, ftp ? "true" : dav, ftp ? "true" : dav,
                 ftp ? "true" : dav, ftp ? "true" : dav,
                 ftp && bfpilot_net_can_store_unique_ftp()
                     ? "true" : "false") != 0)) rc = -ENOMEM;
    bfpilot_net_record_clear(&record);
  }
  if(!rc && json_append(&b, ",\"entries\":[") != 0) rc = -ENOMEM;
  struct smb_json_entries list = {&b, 1, is_root};
  bfpilot_io_t *endpoint = NULL;
  bfpilot_io_dir_t *dir = NULL;
  if(!rc && is_root) rc = bfpilot_net_records(net_root_entry, &list);
  if(!rc && !is_root) rc = bfpilot_io_endpoint(path, &endpoint);
  if(!rc && !is_root) rc = bfpilot_io_opendir(endpoint, path, &dir);
  while(!rc && dir) {
    char name[256];
    struct stat st;
    int got = bfpilot_io_readdir(dir, name, sizeof(name), &st);
    if(got <= 0) {
      rc = got;
      break;
    }
    bfpilot_smb_entry_t entry = {.name = name, .directory = S_ISDIR(st.st_mode),
                               .size = st.st_size, .mtime = st.st_mtime};
    rc = smb_json_entry(&entry, &list);
  }
  if(dir) {
    int closed = bfpilot_io_closedir(dir);
    if(!rc) rc = closed;
  }
  bfpilot_io_end(endpoint);
  if(!rc && json_append(&b, "]}") != 0) rc = -ENOMEM;
  if(rc) {
    free(b.data);
    return serve_error(req, net_http_status(rc), net_error_text(rc));
  }
  return serve_owned(req, 200, b.data, b.len);
}
#endif

static int
list_request(const http_request_t *req) {
  char path_in[1024];
  char path[1024];
  char fast[32];
  int fast_mode = websrv_get_query_arg(req, "fast", fast, sizeof(fast)) &&
                  strcmp(fast, "0") != 0;
  if(!websrv_get_query_arg(req, "path", path_in, sizeof(path_in)) ||
     !path_is_safe(path_in)) {
    return serve_error(req, 400, "missing or unsafe path");
  }
  if(bfpilot_smb_path(path_in))return smb_list_request(req,path_in);
#ifdef BFPILOT_ENABLE_NET_READ
  if(bfpilot_net_path(path_in))return net_list_request(req,path_in);
#endif
  if(path_for_list(path_in, path, sizeof(path)) != 0) {
    return serve_error(req, 404, "path not found");
  }

  DIR *d = opendir(path);
  if(!d) return serve_error(req, 404, strerror(errno));

  json_buf_t b = {0};
  if(json_grow(&b, 64U * 1024U) != 0 ||
     json_append(&b, "{\"ok\":true,\"path\":") != 0 ||
     json_string(&b, path) != 0 ||
     json_appendf(&b, ",\"fast\":%s,\"entries\":[",
                  fast_mode ? "true" : "false") != 0) {
    closedir(d);
    free(b.data);
    return -1;
  }

  int first = 1;
  int error = 0;
  unsigned long skipped = 0;
  for(;;) {
    errno = 0;
    struct dirent *ent = readdir(d);
    if(!ent) {
      error = errno;
      break;
    }
    if(!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
    char full[1024];
    if(join_path_checked(full, sizeof(full), path, ent->d_name) != 0) {
      skipped++;
      continue;
    }
    struct stat st;
    if(bfpilot_fs_fstatat(dirfd(d), ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
      if(errno == ENOENT) continue;
      /* A failing drive must not be read further. Other errors concern one item. */
      if(errno != EIO && errno != ESTALE && errno != EBADF && errno != EFAULT) {
        skipped++;
        continue;
      }
      error = errno;
      break;
    }
    char stamp[ENTRY_STAMP];
    entry_stamp(stamp, &st);
    if((!first && json_append(&b, ",") != 0) ||
       json_append(&b, "{\"name\":") != 0 ||
       json_string(&b, ent->d_name) != 0 ||
       json_appendf(&b, ",\"stamp\":\"%s\",\"dir\":%s,\"mode\":%u", stamp,
                    S_ISDIR(st.st_mode) ? "true" : "false",
                    (unsigned)(st.st_mode & 07777)) != 0 ||
       (!fast_mode &&
        json_appendf(&b, ",\"size\":%ld,\"mtime\":%ld",
                     (long)st.st_size, (long)st.st_mtime) != 0) ||
       json_append(&b, "}") != 0) {
      error = ENOMEM;
      break;
    }
    first = 0;
  }
  if(closedir(d) != 0 && error == 0) error = errno;
  if(error) {
    free(b.data);
    return serve_error(req, 500, strerror(error));
  }
  if(json_appendf(&b, "],\"skipped\":%lu}", skipped) != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}


typedef struct fs_total_info {
  int ok;
  unsigned long long total;
  unsigned long long free_bytes;
  unsigned long long available;
  unsigned long long reserved;
  unsigned long long used;
  unsigned long long usable_total;
  unsigned long long usable_used;
  double used_pct;
  double usable_used_pct;
} fs_total_info_t;

static void
fs_totals(const char *path, fs_total_info_t *info);
static void fs_total_values(fs_total_info_t *info, unsigned long long total,
                             unsigned long long free_bytes,
                             unsigned long long available) {
  memset(info,0,sizeof(*info));
  info->total=total;info->free_bytes=free_bytes;info->available=available;
  info->reserved=free_bytes>available?free_bytes-available:0;
  info->used=total>free_bytes?total-free_bytes:0;
  info->usable_total=total>info->reserved?total-info->reserved:total;
  info->usable_used=info->usable_total>available?info->usable_total-available:0;
  info->used_pct=total?((double)info->used*100)/total:0;
  info->usable_used_pct=info->usable_total?((double)info->usable_used*100)/info->usable_total:0;
  info->ok=1;
}


static int
stat_request(const http_request_t *req) {
  char path[1024];
  if(!websrv_get_query_arg(req, "path", path, sizeof(path)) ||
     !path_is_safe(path)) {
    return serve_error(req, 400, "missing or unsafe path");
  }
#ifdef BFPILOT_ENABLE_NET_READ
  char query[4];
  if(websrv_get_query_arg(req, "davRevision", query, sizeof(query))) {
    if(strcmp(query, "1") || !bfpilot_io_network_path(path))
      return serve_error(req, 400, "a WebDAV file path is required");
    bfpilot_io_t *endpoint = NULL;
    char revision[17], etag[BFPILOT_NET_ETAG_MAX];
    int rc = bfpilot_io_endpoint(path, &endpoint);
    if(!rc) rc = bfpilot_io_dav_file_version(endpoint, path, revision, etag);
    bfpilot_io_end(endpoint);
    if(rc == -ENOENT) {
      static const char missing[] = "{\"ok\":true,\"exists\":false}";
      return websrv_send(req->fd, 200, "application/json", missing, sizeof(missing) - 1);
    }
    if(rc == -ENOTSUP)
      return serve_error(req, 409, "Replacing this destination requires a regular WebDAV file with a strong revision");
    if(rc) return serve_error(req, 502, strerror(-rc));
    char reply[96];
    snprintf(reply, sizeof(reply), "{\"ok\":true,\"exists\":true,\"revision\":\"%s\"}", revision);
    return websrv_send(req->fd, 200, "application/json", reply, strlen(reply));
  }
#endif
  struct stat st;
  fs_total_info_t fs = {0};
  int remote = bfpilot_io_virtual_path(path);
  if(remote) {
    bfpilot_io_t *endpoint=NULL;int rc=bfpilot_io_endpoint(path,&endpoint);
    if(!rc)rc=bfpilot_io_lstat(endpoint,path,&st);
    if(!rc) {
      bfpilot_io_space_t space;
      if(!bfpilot_io_space(endpoint,path,&space))
        fs_total_values(&fs,space.total,space.free_bytes,space.available);
    }
    bfpilot_io_end(endpoint);
    if(rc)return serve_error(req,rc==-ENOENT?404:502,net_error_text(rc));
  } else if(lstat(path, &st) != 0) return serve_error(req, 404, strerror(errno));

  json_buf_t b = {0};
  char stamp[ENTRY_STAMP] = "";
  if(!remote) { fs_totals(path, &fs); entry_stamp(stamp, &st); }
  if(json_append(&b, "{\"ok\":true,\"path\":") != 0 ||
     json_string(&b, path) != 0 ||
     json_appendf(&b,
                  ",\"stamp\":\"%s\",\"remote\":%s,\"dir\":%s,\"mode\":%u,\"size\":%ld,\"mtime\":%ld,\"dev\":%lu,"
                  "\"statvfs\":%s,\"totalBytes\":%llu,\"freeBytes\":%llu,"
                  "\"availableBytes\":%llu,\"reservedBytes\":%llu,"
                  "\"usedBytes\":%llu,\"usedPercent\":%.2f,"
                  "\"usableTotalBytes\":%llu,\"usableUsedBytes\":%llu,"
                  "\"usableUsedPercent\":%.2f}",
                  stamp,remote?"true":"false",S_ISDIR(st.st_mode) ? "true" : "false",
                  remote?0:(unsigned)(st.st_mode & 07777),
                  (long)st.st_size, (long)st.st_mtime,
                  remote?0:(unsigned long)st.st_dev, fs.ok ? "true" : "false",
                  fs.total, fs.free_bytes, fs.available, fs.reserved,
                  fs.used, fs.used_pct, fs.usable_total, fs.usable_used,
                  fs.usable_used_pct) != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}


/* One read-only size worker, independent of the transfer slot. Selecting a new
 * folder cancels the old walk; a lease stops abandoned browser requests. */
typedef struct du_counts {
  atomic_ulong bytes;
  atomic_long entries, files, dirs;
  int background;
  long deadline;
} du_counts_t;
static struct {
  pthread_mutex_t lock;
  atomic_int busy;
  atomic_long lease_ms;
  unsigned long id;
  char path[1024];
  int error;
  du_counts_t counts;
} g_du = {.lock = PTHREAD_MUTEX_INITIALIZER};
struct du_arg { char path[1024]; dev_t device; };

static int du_cancelled(void *context) {
  du_counts_t *du = context;
  return du->background ? transfer_job_busy() || atomic_load(&g_du_cancel) ||
      monotonic_ms() - atomic_load(&g_du.lease_ms) > 30000 :
      monotonic_ms() > du->deadline;
}
static int du_entry(const char *path, const char *relative,
                     const struct stat *st, void *context) {
  (void)path; (void)relative;
  du_counts_t *du = context;
  int directory = S_ISDIR(st->st_mode);
  unsigned long size = !directory && st->st_size > 0 ? (unsigned long)st->st_size : 0;
  if(size > ULONG_MAX - atomic_load(&du->bytes) ||
     atomic_load(&du->entries) == LONG_MAX) return -EOVERFLOW;
  atomic_fetch_add(&du->entries, 1);
  atomic_fetch_add(&du->bytes, size);
  atomic_fetch_add(directory ? &du->dirs : &du->files, 1);
  return 0;
}
static void *du_worker(void *context) {
  struct du_arg *arg = context;
  int rc;
  if(bfpilot_io_virtual_path(arg->path)) {
    bfpilot_io_t *endpoint=NULL;rc=bfpilot_io_endpoint(arg->path,&endpoint);
    if(!rc)rc=bfpilot_io_walk(endpoint,arg->path,0,du_entry,du_cancelled,&g_du.counts);
    bfpilot_io_end(endpoint);
  } else rc = bfpilot_tree_walk(arg->path, arg->device, du_entry, du_cancelled,&g_du.counts);
  pthread_mutex_lock(&g_du.lock);
  g_du.error = rc ? -rc : 0;
  atomic_store(&g_du.busy, 0);
  pthread_mutex_unlock(&g_du.lock);
  free(arg);
  return NULL;
}
static int du_response(const http_request_t *req, const char *path,
                        du_counts_t *du, int busy, unsigned long id, int error) {
  json_buf_t b = {0};
  if(json_appendf(&b, "{\"ok\":%s,\"busy\":%s,\"id\":%lu,\"path\":",
      error ? "false" : "true", busy ? "true" : "false", id) != 0 ||
     json_string(&b, path) != 0 ||
     json_appendf(&b, ",\"size\":%lu,\"entries\":%ld,\"files\":%ld,"
      "\"dirs\":%ld,\"truncated\":%s,\"errno\":%d,\"error\":",
      atomic_load(&du->bytes), atomic_load(&du->entries),
      atomic_load(&du->files), atomic_load(&du->dirs),
      busy || error ? "true" : "false", error) != 0 ||
     json_string(&b, error ? strerror(error) : "") != 0 ||
     json_append(&b, "}") != 0) { free(b.data); return -1; }
  return serve_owned(req, error ? 500 : 200, b.data, b.len);
}
static int du_request(const http_request_t *req) {
  char path[1024], async_s[16], id_s[32], cancel_s[16];
  if(!websrv_get_query_arg(req, "path", path, sizeof(path)) || !path_is_safe(path))
    return serve_error(req, 400, "missing or unsafe path");
  int asynchronous = websrv_get_query_arg(req, "async", async_s, sizeof(async_s)) &&
                     !strcmp(async_s, "1");
  if(!asynchronous) {
    if(bfpilot_io_virtual_path(path))return serve_error(req,400,"remote folder size requires async=1");
    /* Preserve quick legacy queries, but never monopolize an HTTP thread for
     * an unbounded crawl. Large callers must use the background/poll API. */
    struct stat st;
    if(lstat(path, &st) != 0) return serve_error(req, 404, strerror(errno));
    du_counts_t counts = {.deadline = monotonic_ms() + 200};
    int rc = bfpilot_tree_walk(path, st.st_dev, du_entry, du_cancelled, &counts);
    return du_response(req, path, &counts, 0, 0, rc == -ECANCELED ? ETIMEDOUT : -rc);
  }
  int has_id = websrv_get_query_arg(req, "id", id_s, sizeof(id_s));
  unsigned long id = has_id ? strtoul(id_s, NULL, 10) : 0;
  int cancel = websrv_get_query_arg(req, "cancel", cancel_s, sizeof(cancel_s)) &&
               !strcmp(cancel_s, "1");
  pthread_mutex_lock(&g_du.lock);
  if(has_id && (id != g_du.id || strcmp(path, g_du.path))) {
    pthread_mutex_unlock(&g_du.lock);
    return serve_error(req, 404, "size request expired");
  }
  if(cancel) {
    atomic_store(&g_du_cancel, 1);
  } else if(!has_id) {
    if(atomic_load(&g_du.busy)) {
      atomic_store(&g_du_cancel, 1);
      pthread_mutex_unlock(&g_du.lock);
      return serve_error(req, 409, "previous size request is cancelling");
    }
    if(transfer_job_busy()) {
      pthread_mutex_unlock(&g_du.lock);
      return serve_error(req, 409, "folder size is unavailable during a transfer");
    }
    struct du_arg *arg = calloc(1, sizeof(*arg));
    struct stat st={0};
    if(!arg || (!bfpilot_io_virtual_path(path) && lstat(path, &st) != 0)) {
      int error = arg ? errno : ENOMEM;
      free(arg); pthread_mutex_unlock(&g_du.lock);
      return serve_error(req, 500, strerror(error));
    }
    snprintf(arg->path, sizeof(arg->path), "%s", path);
    arg->device = st.st_dev;
    snprintf(g_du.path, sizeof(g_du.path), "%s", path);
    g_du.id++;
    g_du.error = 0;
    atomic_store(&g_du.counts.bytes, 0);
    atomic_store(&g_du.counts.entries, 0);
    atomic_store(&g_du.counts.files, 0);
    atomic_store(&g_du.counts.dirs, 0);
    g_du.counts.background = 1;
    atomic_store(&g_du_cancel, 0);
    atomic_store(&g_du.lease_ms, monotonic_ms());
    atomic_store(&g_du.busy, 1);
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&thread, &attr, du_worker, arg);
    pthread_attr_destroy(&attr);
    if(rc) { free(arg); g_du.error = rc; atomic_store(&g_du.busy, 0); }
  }
  atomic_store(&g_du.lease_ms, monotonic_ms());
  int result = du_response(req, g_du.path, &g_du.counts,
                           atomic_load(&g_du.busy), g_du.id, g_du.error);
  pthread_mutex_unlock(&g_du.lock);
  return result;
}

typedef struct shortcut_entry {
  char label[64];
  char path[1024];
} shortcut_entry_t;

static pthread_mutex_t shortcuts_lock = PTHREAD_MUTEX_INITIALIZER;

static int
shortcut_path_valid(const char *path) {
  return path_is_safe(path) &&
         (!bfpilot_io_virtual_path(path) || bfpilot_io_validate_virtual_path(path) == 0);
}

static void
sanitize_shortcut_label(char *out, size_t out_size, const char *label,
                        const char *path) {
  const char *src = label && label[0] ? label : safe_basename_label(path);
  size_t pos = 0;
  if(out_size == 0) return;
  for(const unsigned char *p = (const unsigned char *)src;
      *p && pos + 1 < out_size; p++) {
    if(*p < 0x20 || *p == '\t') {
      if(pos > 0 && out[pos - 1] != ' ') out[pos++] = ' ';
    } else {
      out[pos++] = (char)*p;
    }
  }
  while(pos > 0 && out[pos - 1] == ' ') pos--;
  out[pos] = 0;
  if(!out[0]) snprintf(out, out_size, "%s", safe_basename_label(path));
}


static int
read_shortcuts(shortcut_entry_t *items, int max_items) {
  FILE *file = fopen(BFPILOT_SHORTCUTS_PATH, "r");
  if(!file) return errno == ENOENT ? 0 : -errno;

  int count = 0;
  char line[sizeof(items[0].label) + sizeof(items[0].path) + 1];
  while(count < max_items && fgets(line, sizeof(line), file)) {
    char *nl = strpbrk(line, "\r\n");
    if(!nl && !feof(file)) {
      int ch;
      do { ch = fgetc(file); } while(ch != '\n' && ch != EOF);
      continue;
    }
    if(nl) *nl = 0;
    char *tab = strchr(line, '\t');
    if(!tab) continue;
    *tab++ = 0;
    if(strlen(tab) >= sizeof(items[count].path) || !shortcut_path_valid(tab)) continue;
    sanitize_shortcut_label(items[count].label, sizeof(items[count].label),
                            line, tab);
    snprintf(items[count].path, sizeof(items[count].path), "%s", tab);
    count++;
  }
  int error = ferror(file) ? (errno ? errno : EIO) : 0;
  if(fclose(file) != 0 && !error) error = errno;
  if(error) return -error;
  return count;
}


static int
write_shortcuts(const shortcut_entry_t *items, int count) {
  ensure_bfpilot_dir();
  FILE *file = fopen(BFPILOT_SHORTCUTS_TMP, "w");
  if(!file) return -errno;
  int error = 0;
  for(int i = 0; i < count; i++) {
    if(fprintf(file, "%s\t%s\n", items[i].label, items[i].path) < 0) {
      error = errno ? errno : EIO;
      break;
    }
  }
  if(!error && (fflush(file) != 0 || fsync(fileno(file)) != 0)) error = errno;
  if(fclose(file) != 0 && !error) error = errno;
  if(!error && rename(BFPILOT_SHORTCUTS_TMP, BFPILOT_SHORTCUTS_PATH) != 0)
    error = errno;
  if(error) unlink(BFPILOT_SHORTCUTS_TMP);
  return -error;
}


static void
fs_totals(const char *path, fs_total_info_t *info) {
  struct statvfs vfs;
  memset(info, 0, sizeof(*info));
  if(statvfs(path, &vfs) != 0) return;

  /* Counts are in f_frsize units. The preferred I/O size can be different,
   * especially on removable media. Do not wrap a bogus size into a drive. */
  unsigned long long block = vfs.f_frsize ? vfs.f_frsize : vfs.f_bsize;
  if(!block || vfs.f_blocks > ULLONG_MAX / block ||
     vfs.f_bfree > vfs.f_blocks || vfs.f_bavail > vfs.f_bfree) return;
  fs_total_values(info, vfs.f_blocks * block, vfs.f_bfree * block, vfs.f_bavail * block);
}


static int
append_place_info(json_buf_t *b, int *first, const char *label,
                  const char *path, const char *kind, int custom,
                  const struct stat *st) {
  if(!*first && json_append(b, ",") != 0) return -1;
  *first = 0;

  fs_total_info_t fs = {0};
  if(st) fs_totals(path, &fs);

  if(json_append(b, "{\"label\":") != 0 ||
     json_string(b, label && label[0] ? label : safe_basename_label(path)) != 0 ||
     json_append(b, ",\"path\":") != 0 ||
     json_string(b, path) != 0 ||
     json_append(b, ",\"kind\":") != 0 ||
     json_string(b, kind ? kind : "path") != 0 ||
     json_appendf(b,
                  ",\"custom\":%s,\"mounted\":true,\"dev\":%lu,"
                  "\"statvfs\":%s,\"totalBytes\":%llu,\"freeBytes\":%llu,"
                  "\"availableBytes\":%llu,\"reservedBytes\":%llu,"
                  "\"usedBytes\":%llu,\"usedPercent\":%.2f,"
                  "\"usableTotalBytes\":%llu,\"usableUsedBytes\":%llu,"
                  "\"usableUsedPercent\":%.2f,"
                  "\"writable\":null,\"writeProbe\":\"skipped-read-only\"}",
                  custom ? "true" : "false",
                  st ? (unsigned long)st->st_dev : 0UL, fs.ok ? "true" : "false",
                  fs.total, fs.free_bytes, fs.available, fs.reserved,
                  fs.used, fs.used_pct, fs.usable_total, fs.usable_used,
                  fs.usable_used_pct) != 0) {
    return -1;
  }
  return 0;
}


static int
append_fs_place(json_buf_t *b, int *first, const char *label,
                const char *path, const char *kind, int custom) {
  struct stat st;
  int network = bfpilot_io_virtual_path(path);
  if(!network && (lstat(path, &st) || !S_ISDIR(st.st_mode))) return 0;
  return append_place_info(b, first, label, path, kind, custom, network ? NULL : &st);
}


static int
append_mount_candidate(json_buf_t *b, int *first, const char *path,
                       const char *kind, dev_t mnt_dev) {
  struct stat st;
  if(lstat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return 0;

  if(st.st_dev == mnt_dev) {
    return 0;
  }

  char label[64];
  if(!strcmp(path, "/mnt/ext1")) {
    snprintf(label, sizeof(label), "M.2 SSD");
  } else if(!strcmp(path, "/mnt/ext0")) {
    snprintf(label, sizeof(label), "USB Extended");
  } else if(!strncmp(path, "/mnt/usb", 8)) {
    snprintf(label, sizeof(label), "USB Drive %s", path + strlen("/mnt/usb"));
  } else {
    snprintf(label, sizeof(label), "%s", path + strlen("/mnt/"));
    for(char *p = label; *p; p++) *p = (char)toupper((unsigned char)*p);
  }
  return append_place_info(b, first, label, path, kind, 0, &st);
}


struct smb_places {json_buf_t *buffer;int *first;};
static int append_smb_place(const bfpilot_smb_record_t *record,void *context) {
  struct smb_places *places=context;char path[64];snprintf(path,sizeof(path),"/smb/%s",record->id);
  return append_fs_place(places->buffer,places->first,record->label,path,"network",0);
}
#ifdef BFPILOT_ENABLE_NET_READ
static int append_net_place(const bfpilot_net_record_t *record, int has_password,
                            void *context) {
  (void)has_password;
  struct smb_places *places = context;
  char path[32];
  snprintf(path, sizeof(path), "/net/%s", record->id);
  return append_fs_place(places->buffer, places->first, record->label,
                         path, "network", 0);
}
#endif
static int
places_request(const http_request_t *req) {
  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":true,\"networkProtocols\":[\"smb\""
#ifdef BFPILOT_ENABLE_NET_READ
                      ",\"ftp\",\"webdav\""
#endif
                      "],\"places\":[") != 0) return -1;
  int first = 1;

  if(append_fs_place(&b, &first, "Root", "/", "root", 0) != 0 ||
     append_fs_place(&b, &first, "Homebrew", "/data/homebrew", "homebrew", 0) != 0 ||
     append_fs_place(&b, &first, "Mounts", "/mnt", "mounts", 0) != 0 ||
     append_fs_place(&b, &first, "User", "/user", "user", 0) != 0 ||
     append_fs_place(&b, &first, "Data", "/data", "internal", 0) != 0) {
    free(b.data);
    return -1;
  }

#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  {
    char volume[1024];
    int writable = 0;
    if(!bfpilot_ntfs_selected_volume(volume, &writable) &&
       append_fs_place(&b, &first, "NTFS volume", BFPILOT_NTFS_IMAGE_ROOT, "ntfs", 0) != 0) {
      free(b.data);
      return -1;
    }
  }
#endif

  /* Reuse the exact same USB and extended drive snapshot in both arrays.
   * A disconnect during this request cannot turn one slot into two answers. */
  size_t mounts_start = b.len;
  struct stat mnt_st;
  if(lstat("/mnt", &mnt_st) == 0 && S_ISDIR(mnt_st.st_mode)) {
    static const char *const kinds[] = {"usb", "ext"};
    for(int kind = 0; kind < 2; ++kind) {
      for(int i = 0; i < 8; ++i) {
        char path[24];
        snprintf(path, sizeof(path), "/mnt/%s%d", kinds[kind], i);
        if(append_mount_candidate(&b, &first, path, kinds[kind], mnt_st.st_dev)) {
          free(b.data);
          return -1;
        }
      }
    }
  }
  if(b.data[mounts_start] == ',') ++mounts_start;
  size_t mounts_len = b.len - mounts_start;

  /* Saved connections that cannot be read must not take the drives away. */
  if(append_fs_place(&b, &first, "Network", "/smb", "network", 0) != 0) {
    free(b.data);
    return -1;
  }
  struct smb_places network = {&b, &first};
  size_t places_len = b.len;
  int rc = bfpilot_smb_records(append_smb_place, &network);
  if(rc) {
    bfpilot_log("saved SMB connections unavailable rc=%d", rc);
    b.data[b.len = places_len] = 0;
  }
#ifdef BFPILOT_ENABLE_NET_READ
  places_len = b.len;
  rc = bfpilot_net_records(append_net_place, &network);
  if(rc) {
    bfpilot_log("saved FTP and WebDAV connections unavailable rc=%d", rc);
    b.data[b.len = places_len] = 0;
  }
#endif

  shortcut_entry_t shortcuts[BFPILOT_MAX_SHORTCUTS];
  int shortcut_count = read_shortcuts(shortcuts, BFPILOT_MAX_SHORTCUTS);
  if(shortcut_count < 0) {
    free(b.data);
    return serve_error(req, 500, "cannot read saved shortcuts");
  }
  for(int i = 0; i < shortcut_count; i++) {
    if(append_fs_place(&b, &first, shortcuts[i].label, shortcuts[i].path,
                       "custom", 1) != 0) {
      free(b.data);
      return -1;
    }
  }

#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if(json_appendf(&b, "],\"usbDevices\":\"%llx\",\"mounts\":[",
                 (unsigned long long)bfpilot_ntfs_device_hint()) != 0) {
#else
  if(json_append(&b, "],\"mounts\":[") != 0) {
#endif
    free(b.data);
    return -1;
  }

  if(json_grow(&b, mounts_len)) { free(b.data); return -1; }
  memcpy(b.data + b.len, b.data + mounts_start, mounts_len);
  b.len += mounts_len;
  b.data[b.len] = 0;

  if(json_append(&b, "]}") != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}


enum shortcut_action { SHORTCUT_ADD, SHORTCUT_REMOVE, SHORTCUT_RENAME };

static int
update_shortcut_request(const http_request_t *req, enum shortcut_action action) {
  char label[128] = "", path[1024];
  if(!websrv_get_query_arg(req, "path", path, sizeof(path)) ||
     !shortcut_path_valid(path)) {
    return serve_error(req, 400, "bad shortcut path");
  }
  if(action != SHORTCUT_REMOVE &&
     !websrv_get_query_arg(req, "label", label, sizeof(label)) &&
     action == SHORTCUT_RENAME)
    return serve_error(req, 400, "missing shortcut label");

  if(action == SHORTCUT_ADD) {
    struct stat st;
    if(bfpilot_io_virtual_path(path)) {
      bfpilot_io_t *endpoint = NULL;
      int rc = bfpilot_io_endpoint(path, &endpoint);
      if(!rc) rc = bfpilot_io_lstat(endpoint, path, &st);
      bfpilot_io_end(endpoint);
      if(rc)
        return serve_error(req, rc == -EINVAL ? 400 : rc == -ENOENT ? 404 : 502,
                           strerror(-rc));
    } else if(stat(path, &st) != 0) {
      return serve_error(req, 404, "shortcut target is not a folder");
    }
    if(!S_ISDIR(st.st_mode))
      return serve_error(req, 404, "shortcut target is not a folder");
  }

  shortcut_entry_t shortcuts[BFPILOT_MAX_SHORTCUTS];
  char updated_label[sizeof(shortcuts[0].label)];
  pthread_mutex_lock(&shortcuts_lock);
  int count = read_shortcuts(shortcuts, BFPILOT_MAX_SHORTCUTS);
  if(count < 0) {
    pthread_mutex_unlock(&shortcuts_lock);
    return serve_error(req, 500, "cannot read saved shortcuts");
  }
  int index = -1;
  for(int i = 0; i < count; i++) {
    if(!strcmp(shortcuts[i].path, path)) {
      index = i;
      break;
    }
  }
  if(index < 0) {
    if(action != SHORTCUT_ADD) {
      pthread_mutex_unlock(&shortcuts_lock);
      return serve_error(req, 404, "shortcut not found");
    }
    if(count >= BFPILOT_MAX_SHORTCUTS) {
      pthread_mutex_unlock(&shortcuts_lock);
      return serve_error(req, 409, "shortcut limit reached");
    }
    index = count++;
  }
  if(action == SHORTCUT_REMOVE) {
    int out = index;
    for(int i = index + 1; i < count; i++) {
      if(strcmp(shortcuts[i].path, path)) shortcuts[out++] = shortcuts[i];
    }
    count = out;
  } else {
    sanitize_shortcut_label(updated_label, sizeof(updated_label), label, path);
    snprintf(shortcuts[index].label, sizeof(shortcuts[index].label), "%s", updated_label);
    snprintf(shortcuts[index].path, sizeof(shortcuts[index].path), "%s", path);
  }
  int rc = write_shortcuts(shortcuts, count);
  pthread_mutex_unlock(&shortcuts_lock);
  if(rc) return serve_error(req, 500, strerror(-rc));
  bfpilot_log("shortcut %s path=%s",
              action == SHORTCUT_ADD ? "add" : action == SHORTCUT_RENAME ? "rename" : "delete",
              path);

  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":true") != 0 ||
     (action != SHORTCUT_REMOVE &&
      (json_append(&b, ",\"label\":") != 0 || json_string(&b, updated_label) != 0)) ||
     json_append(&b, ",\"path\":") != 0 ||
     json_string(&b, path) != 0 ||
     json_append(&b, "}") != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}


static int
spawn_copy_or_move_values(const http_request_t *req, int is_move,
                          const char *src, const char *dst, int overwrite,
                          const char *revision, int ftp_publish, int resume, const char *expected, const char *approved) {
  int source_ok = path_is_safe(src);
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  int ntfs_source = bfpilot_ntfs_path(src);
  int ntfs_destination = bfpilot_ntfs_path(dst);
  if(ntfs_source && ntfs_destination)
    return serve_error(req, 409, "Within one NTFS image use Rename to move; copying inside the image is not supported");
  if(ntfs_source && is_move)
    return serve_error(req, 409, "Copy out of the NTFS image, then delete the original there");
  if(ntfs_destination) {
    if(!bfpilot_ntfs_folder_creation_enabled())
      return serve_error(req, 403, "NTFS image writes are disabled");
    if(bfpilot_io_virtual_path(src) || !bfpilot_ntfs_root_length(dst, 0))
      return serve_error(req, 400, "copy into an NTFS image from console storage");
  }
  if(ntfs_source)
    source_ok = bfpilot_ntfs_root_length(src, 1) != 0;
  int destination_ok = ntfs_destination || path_is_safe(dst);
#else
  int destination_ok = path_is_safe(dst);
#endif
  if(!source_ok || !destination_ok) {
    return serve_error(req, 400, "bad src/dst");
  }
  if(!strcmp(src, dst)) return serve_error(req, 400, "src == dst");
  if(*revision && (!overwrite || !bfpilot_io_network_path(dst) || !dav_revision_valid(revision)))
    return serve_error(req, 400, "invalid WebDAV replacement revision");
  if(ftp_publish && (*revision || !bfpilot_io_network_path(dst)))
    return serve_error(req, 400, "FTP publication requires an FTP destination");
  if(overwrite && bfpilot_io_network_path(dst) && !*revision && !ftp_publish)
    return serve_error(req, 409, "Review the destination revision before replacing a WebDAV file");

  const char *base = path_basename(src);
  char final_dst[1024];
  if(join_path_checked(final_dst, sizeof(final_dst), dst, base) != 0) {
    return serve_error(req, 400, "target path too long");
  }

  struct stat final_st;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  struct bfntfs_entry final_entry;
  if(bfpilot_ntfs_path(dst) ? !overwrite && !bfpilot_ntfs_resolve(final_dst, &final_entry)
                            : !overwrite && lstat(final_dst, &final_st) == 0)
#else
  if(!overwrite && lstat(final_dst, &final_st) == 0)
#endif
  {
    if(!bfpilot_io_virtual_path(dst)) {
      char stamp[ENTRY_STAMP], reply[320];
      if(approval_stamp(final_dst, &final_st, stamp))
        return serve_error(req, 409, "Cannot verify merge destination");
      snprintf(reply, sizeof(reply), "{\"ok\":false,\"error\":\"destination already exists\",\"stamps\":[\"%s\"]}", stamp);
      return websrv_send_text(req->fd, 409, "application/json", reply);
    }
    return serve_error(req, 409, "destination already exists");
  }
  if(overwrite && expected && *expected && (!approved || !*approved) && !bfpilot_io_virtual_path(dst))
    return serve_error(req, 409, "The destination changed. Check the folder before retrying.");
  char actual[ENTRY_STAMP];
  if(approved && *approved && (!overwrite || lstat(final_dst, &final_st) ||
      approval_stamp(final_dst, &final_st, actual) || strcmp(actual, approved)))
    return serve_error(req, 409, "The destination changed. Check the folder before retrying.");

  if(!job_begin(is_move ? "move" : "copy")) {
    return serve_error(req, 409, "another file-manager job is already running");
  }
  unsigned long sequence = atomic_load(&job_sequence);
  bfpilot_log("transfer job begin verb=%s src=%s dst=%s",
              is_move ? "move" : "copy", src, dst);

  struct copy_arg *a = calloc(1, sizeof(*a));
  if(!a) {
    job_end(-1, "alloc");
    return serve_error(req, 500, "alloc");
  }
  snprintf(a->src, sizeof(a->src), "%s", src);
  snprintf(a->dst, sizeof(a->dst), "%s", dst);
  if(approved) snprintf(a->approved, sizeof(a->approved), "%s", approved);
  if(expected) snprintf(a->expected, sizeof(a->expected), "%s", expected);
  a->is_move = is_move;
  a->resume = resume;
  a->overwrite = overwrite;
  a->ftp_publish = ftp_publish;
  snprintf(a->revision, sizeof(a->revision), "%s", revision);

  pthread_t t;
  pthread_attr_t at;
  pthread_attr_init(&at);
  pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
  /* Existing destination-merge validation remains depth-bounded; provision
   * its worst-case path frames explicitly instead of relying on libc defaults. */
  int stack_rc = pthread_attr_setstacksize(&at, 512 * 1024);
  if(stack_rc != 0) {
    pthread_attr_destroy(&at);
    free(a); errno = stack_rc; job_end(-1, "worker stack");
    return serve_error(req, 500, "worker stack");
  }
  int trc = pthread_create(&t, &at, copy_worker, a);
  pthread_attr_destroy(&at);
  if(trc != 0) {
    free(a);
    job_end(-1, "pthread_create");
    return serve_error(req, 500, "could not start job");
  }

  json_buf_t b = {0};
  if(json_appendf(&b, "{\"ok\":true,\"jobId\":%lu,\"verb\":\"%s\",\"src\":", sequence,
                  is_move ? "move" : "copy") != 0 ||
     json_string(&b, src) != 0 ||
     json_append(&b, ",\"dst\":") != 0 ||
     json_string(&b, dst) != 0 ||
     json_append(&b, "}") != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}


static int
spawn_copy_or_move(const http_request_t *req, int is_move) {
  char src[1024], dst[1024], overwrite_text[16], revision[17] = {0};
  if(!websrv_get_query_arg(req, "src", src, sizeof(src)) ||
     !websrv_get_query_arg(req, "dst", dst, sizeof(dst))) {
    return serve_error(req, 400, "bad src/dst");
  }
  int overwrite = websrv_get_query_arg(req, "overwrite", overwrite_text,
                                       sizeof(overwrite_text))
                      ? atoi(overwrite_text)
                      : 0;
  errno = 0;
  if(!websrv_get_query_arg(req, "revision", revision, sizeof(revision)) && errno)
    return serve_error(req, 400, "invalid WebDAV replacement revision");
  return spawn_copy_or_move_values(req, is_move, src, dst, overwrite, revision, 0, 0, NULL, NULL);
}


static int
delete_path_protected(const char *path) {
  /* Other spellings of the same folder: "/data/", "//data", "/./data". */
  char plain[1024] = "";
  size_t used = 0;
  while(*path) {
    size_t n = strcspn(path, "/");
    if(n && !(n == 1 && path[0] == '.')) {
      if(used + n + 2 > sizeof(plain)) return 0; /* longer than any of them */
      plain[used++] = '/';
      memcpy(plain + used, path, n);
      plain[used += n] = 0;
    }
    path += n + (path[n] == '/');
  }
  return !plain[0] || !strcmp(plain, "/data") ||
         !strcmp(plain, "/system_data") || !strcmp(plain, "/user");
}


/* The top folder of a drive cannot be removed, so deleting it would empty the
 * whole drive and then report a failure. */
static const char whole_drive[] = "This is a whole drive. Open it to choose what to delete.";
static int
path_is_mount(const char *path, const struct stat *st) {
  char parent[1024];
  struct stat above;
  size_t n = strlen(path);
  if(!S_ISDIR(st->st_mode) || n >= sizeof(parent)) return 0;
  memcpy(parent, path, n + 1);
  while(n > 1 && (parent[n - 1] == '/' || (parent[n - 1] == '.' && parent[n - 2] == '/'))) parent[--n] = 0;
  /* The PS5 mounts a drive on this folder. It is missing until a restart once deleted. */
  if((!strncmp(parent, "/mnt/usb", 8) || !strncmp(parent, "/mnt/ext", 8)) && parent[8] &&
     !parent[8 + strspn(parent + 8, "0123456789")]) return 1;
  while(n > 1 && parent[n - 1] != '/') parent[--n] = 0;
  return stat(parent, &above) == 0 && above.st_dev != st->st_dev;
}


static int
delete_handler_values(const http_request_t *req, const char *path,
                      int recursive, const char *expected) {
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if(bfpilot_ntfs_path(path)) {
    int rc = bfpilot_ntfs_delete_request(req, path, recursive);
    bfpilot_search_mark_stale("delete");
    return rc;
  }
#endif
  if(!path_is_safe(path)) {
    return serve_error(req, 400, "bad path");
  }
  if(delete_path_protected(path)) {
    return serve_error(req, 403, "refusing to delete root path");
  }

  struct stat st;
  bfpilot_io_t *network = NULL;
  if(bfpilot_io_virtual_path(path)) {
    bfpilot_io_t *endpoint=NULL;int rc=bfpilot_io_endpoint(path,&endpoint);
    if(!rc&&!strcmp(path,bfpilot_io_root(endpoint)))rc=-EPERM;
    if(!rc)rc=bfpilot_io_lstat(endpoint,path,&st);
    if(!rc && bfpilot_io_network_path(path)) network = endpoint;
    else bfpilot_io_end(endpoint);
    if(rc)return serve_error(req,rc==-EPERM?403:404,strerror(-rc));
  } else if(lstat(path, &st) != 0) return serve_error(req, 404, strerror(errno));
#ifdef BFPILOT_ENABLE_NET_READ
  if(network && !S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)) {
    bfpilot_io_end(network);
    return serve_error(req, 409, "Only regular files and folders can be deleted on this connection");
  }
#endif
  if(!bfpilot_io_virtual_path(path) && path_is_mount(path, &st))
    return serve_error(req, 403, whole_drive);
  if(S_ISDIR(st.st_mode) && !recursive) {
    bfpilot_io_end(network);
    return serve_error(req, 400, "directory delete needs recursive=1");
  }
  if(!network && !stamp_matches(expected, &st))
    return serve_error(req, 409, "Selection changed. Refresh and try again.");
  if(!job_begin("delete")) {
    bfpilot_io_end(network);
    return serve_error(req, 409, "another file-manager job is already running");
  }

  unsigned long sequence = atomic_load(&job_sequence);
  struct delete_arg *a = calloc(1, sizeof(*a));
  if(!a) {
    bfpilot_io_end(network);
    job_end(-1, "alloc");
    return serve_error(req, 500, "alloc");
  }
  snprintf(a->path, sizeof(a->path), "%s", path);
  if(!network) entry_stamp(a->expected, &st);
#ifdef BFPILOT_ENABLE_NET_READ
  a->network = network;
  a->network_entry = st;
#endif

  pthread_t t;
  pthread_attr_t at;
  pthread_attr_init(&at);
  pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
  /* Existing destination-merge validation remains depth-bounded; provision
   * its worst-case path frames explicitly instead of relying on libc defaults. */
  int stack_rc = pthread_attr_setstacksize(&at, 512 * 1024);
  if(stack_rc != 0) {
    pthread_attr_destroy(&at);
    bfpilot_io_end(network);
    free(a); errno = stack_rc; job_end(-1, "worker stack");
    return serve_error(req, 500, "worker stack");
  }
  int trc = pthread_create(&t, &at, delete_worker, a);
  pthread_attr_destroy(&at);
  if(trc != 0) {
    bfpilot_io_end(network);
    free(a);
    job_end(-1, "pthread_create");
    return serve_error(req, 500, "could not start job");
  }

  json_buf_t b = {0};
  if(json_appendf(&b, "{\"ok\":true,\"jobId\":%lu,\"verb\":\"delete\",\"path\":", sequence) != 0 ||
     json_string(&b, path) != 0 ||
     json_append(&b, "}") != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}


static int
mkdir_handler(const http_request_t *req) {
  char path[1024];
  if(!websrv_get_query_arg(req, "path", path, sizeof(path)) ||
     !path_is_safe(path)) {
    return serve_error(req, 400, "bad path");
  }
  if(bfpilot_io_virtual_path(path)) {
    bfpilot_io_t *endpoint=NULL;int rc=bfpilot_io_endpoint(path,&endpoint);
    if(!rc) rc = bfpilot_io_mkdirs(endpoint,path,0777);
    bfpilot_io_end(endpoint);
    if(rc)return serve_error(req,500,strerror(-rc));
  } else if(bfpilot_drive_missing(path)) {
    return serve_error(req, 409, "The drive is not connected.");
  } else if(mkdirs(path) != 0) return serve_error(req, 500, strerror(errno));
  bfpilot_search_mark_stale("mkdir");

  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":true,\"path\":") != 0 ||
     json_string(&b, path) != 0 ||
     json_append(&b, "}") != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}


/* True when the names differ at most in upper and lower case. Letters outside
 * ASCII are not compared, only that both names have some at the same place. */
static int
same_name_ignoring_case(const char *a, const char *b) {
  const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
  for(;;) {
    if(*x >= 0x80 && *y >= 0x80) {
      while(*x >= 0x80) x++;
      while(*y >= 0x80) y++;
    } else if(tolower(*x) != tolower(*y)) return 0;
    else if(!*x) return 1;
    else x++, y++;
  }
}


/* A rename that only changes upper and lower case finds its own source there. */
static int
rename_target_taken(const char *src, const char *dst) {
  struct stat from, to;
  if(lstat(dst, &to) != 0) return errno == ENOENT ? 0 : -errno;
  if(same_name_ignoring_case(src, dst) && lstat(src, &from) == 0 &&
     from.st_dev == to.st_dev && from.st_ino == to.st_ino &&
     from.st_mode == to.st_mode && from.st_size == to.st_size &&
     from.st_mtime == to.st_mtime &&
     (S_ISDIR(from.st_mode) || from.st_nlink == 1)) return 0;
  return -EEXIST;
}


static int
rename_handler(const http_request_t *req) {
  char src[1024], dst[1024];
  if(!websrv_get_query_arg(req, "src", src, sizeof(src)) ||
     !websrv_get_query_arg(req, "dst", dst, sizeof(dst)))
    return serve_error(req, 400, "bad src/dst");
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if(bfpilot_ntfs_path(src) || bfpilot_ntfs_path(dst)) {
    if(!bfpilot_ntfs_path(src) || !bfpilot_ntfs_path(dst))
      return serve_error(req, 400, "use Copy for transfers between filesystems");
    int rc = bfpilot_ntfs_rename_request(req, src, dst);
    bfpilot_search_mark_stale("rename");
    return rc;
  }
#endif
  if(!path_is_safe(src) || !path_is_safe(dst)) {
    return serve_error(req, 400, "bad src/dst");
  }
  if(bfpilot_io_virtual_path(src) || bfpilot_io_virtual_path(dst)) {
    if(!bfpilot_io_virtual_path(src) || !bfpilot_io_virtual_path(dst))
      return serve_error(req,400,"use Move for transfers between filesystems");
    bfpilot_io_t *endpoint=NULL;int rc=bfpilot_io_endpoint(src,&endpoint);
    if(!rc) rc = bfpilot_io_rename(endpoint,src,dst,0);
    bfpilot_io_end(endpoint);
    if(rc == -ENOTSUP && bfpilot_io_network_path(src))
      return serve_error(req,409,"This FTP server has no safe rename without overwriting");
    if(rc)return serve_error(req,rc==-EEXIST?409:500,strerror(-rc));
  } else {
    const char *name = path_basename(src);
    size_t parent = (size_t)(name - src);
    if((size_t)(path_basename(dst) - dst) != parent || strncmp(src, dst, parent))
      return serve_error(req, 400, "Invalid name");
    int taken = rename_target_taken(src, dst);
    if(taken == -EEXIST) return serve_error(req, 409, "destination already exists");
    if(taken) return serve_error(req, 500, strerror(-taken));
    if(rename(src, dst) != 0) return serve_error(req, 500, strerror(errno));
  }
  bfpilot_search_mark_stale("rename");

  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":true,\"src\":") != 0 ||
     json_string(&b, src) != 0 ||
     json_append(&b, ",\"dst\":") != 0 ||
     json_string(&b, dst) != 0 ||
     json_append(&b, "}") != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}


static int
status_handler(const http_request_t *req) {
  (void)download_expire_pending();
  /* Do not mix the previous item's counts and speed with a new item's path. */
  pthread_mutex_lock(&g_job.lock);
  unsigned long sequence = atomic_load(&job_sequence);
  int busy = atomic_load(&g_job.busy);
  long tb = atomic_load(&g_job.total_bytes);
  long cb = atomic_load(&g_job.copied_bytes);
  int tf = atomic_load(&g_job.total_files);
  int known = atomic_load(&g_job.total_known);
  int plan_files = atomic_load(&g_job.plan_files);
  if(busy && plan_files) {
    long plan_bytes = atomic_load(&g_job.plan_bytes);
    known = 1;
    if(tb < plan_bytes) tb = plan_bytes;
    if(tf < plan_files) tf = plan_files;
  }
  int df = atomic_load(&g_job.done_files);
  int ff = atomic_load(&g_job.failed_files);
  long elapsed_ms = atomic_load(&g_job.elapsed_ms);
  long read_bytes = atomic_load(&g_job.read_bytes);
  long written_bytes = atomic_load(&g_job.written_bytes);
  int last_errno = atomic_load(&g_job.last_errno);
  int pipeline_files = atomic_load(&g_job.pipeline_files);
  int serial_files = atomic_load(&g_job.serial_files);
  int writeback_syncs = atomic_load(&g_job.writeback_syncs);
  int cancel = atomic_load(&g_job.cancel);
  char verb[16], current[sizeof(g_job.current)], source[sizeof(g_job.source)],
       destination[sizeof(g_job.destination)], err[256];
  unsigned long source_dev, destination_dev;
  long started_ms;
  time_t started_at;
  time_t ended_at;

  int batch_index = atomic_load(&g_job.batch_index);
  int batch_total = atomic_load(&g_job.batch_total);
  snprintf(verb, sizeof(verb), "%s", g_job.verb);
  snprintf(current, sizeof(current), "%s", g_job.current);
  snprintf(source, sizeof(source), "%s", g_job.source);
  snprintf(destination, sizeof(destination), "%s", g_job.destination);
  snprintf(err, sizeof(err), "%s", g_job.error);
  source_dev = g_job.source_dev;
  destination_dev = g_job.destination_dev;
  started_ms = g_job.started_ms;
  started_at = g_job.started_at;
  ended_at = g_job.ended_at;

  time_t now = time(NULL);
  time_t ref_at = busy ? now : (ended_at ? ended_at : now);
  long elapsed = started_at > 0 && ref_at > started_at
                     ? (long)(ref_at - started_at)
                     : 0;
  long now_ms = busy ? monotonic_ms() : 0;
  if(busy) elapsed_ms = now_ms > started_ms ? now_ms - started_ms : 0;
  double speed_bps = elapsed_ms > 0 && cb > 0
                         ? ((double)cb * 1000.0) / (double)elapsed_ms
                         : 0.0;
  long speed = speed_bps > 0.0 ? (long)speed_bps : 0;
  double avg_mbps = speed_bps / (1024.0 * 1024.0);

  double instant_bps = 0.0;
  if(busy) {
    long w_dt = now_ms - g_job.window_sample_ms;
    long w_db = cb - g_job.window_sample_bytes;
    if(w_dt >= 600 && w_db >= 0) {
      instant_bps = ((double)w_db * 1000.0) / (double)w_dt;
      g_job.last_instant_bps = instant_bps;
      g_job.window_sample_ms = now_ms;
      g_job.window_sample_bytes = cb;
    } else {
      instant_bps = g_job.last_instant_bps;
    }
  }
  pthread_mutex_unlock(&g_job.lock);

  pthread_mutex_lock(&g_download.lock);
  unsigned long download_id = g_download.id;
  pthread_mutex_unlock(&g_download.lock);
  if(instant_bps <= 0.0 && speed_bps > 0.0) {
    instant_bps = speed_bps;
  }
  long instant_speed = instant_bps > 0.0 ? (long)instant_bps : 0;
  double instant_mbps = instant_bps / (1024.0 * 1024.0);

  long eta = busy && instant_bps > 0.0 && tb > cb
                 ? (long)(((double)(tb - cb) / instant_bps) + 0.999)
                 : (busy && speed > 0 && tb > cb
                        ? (long)(((double)(tb - cb) / speed_bps) + 0.999)
                        : 0);

  json_buf_t b = {0};
  if(json_appendf(&b,
      "{\"ok\":true,\"busy\":%s,\"cancelling\":%s,\"verb\":",
      busy ? "true" : "false", cancel ? "true" : "false") != 0 ||
     json_string(&b, verb) != 0 ||
     json_append(&b, ",\"current\":") != 0 ||
     json_string(&b, current) != 0 ||
     json_append(&b, ",\"error\":") != 0 ||
     json_string(&b, err) != 0 ||
     json_append(&b, ",\"source\":") != 0 ||
     json_string(&b, source) != 0 ||
     json_append(&b, ",\"destination\":") != 0 ||
     json_string(&b, destination) != 0 ||
     json_appendf(&b,
      ",\"jobId\":%lu,\"downloadId\":%lu,\"totalBytes\":%ld,\"copiedBytes\":%ld,"
      "\"totalKnown\":%s,\"totalFiles\":%d,\"doneFiles\":%d,\"failedFiles\":%d,"
      "\"startedAt\":%ld,\"endedAt\":%ld,"
      "\"elapsedSeconds\":%ld,\"elapsedMs\":%ld,"
      "\"bytesRead\":%ld,\"bytesWritten\":%ld,"
      "\"batchIndex\":%d,\"batchTotal\":%d,\"pipelineFiles\":%d,\"serialFiles\":%d,"
      "\"writebackSyncs\":%d,\"copyBufferSize\":%u,"
      "\"sourceDev\":%lu,\"destinationDev\":%lu,\"errno\":%d,"
      "\"speedBytesPerSec\":%ld,\"averageMBps\":%.2f,"
      "\"instantSpeedBytesPerSec\":%ld,\"instantMBps\":%.2f,"
      "\"etaSeconds\":%ld}",
      sequence, download_id, tb, cb, known ? "true" : "false", tf, df, ff, (long)started_at, (long)ended_at,
      elapsed, elapsed_ms, read_bytes, written_bytes,
      batch_index, batch_total, pipeline_files,
      serial_files, writeback_syncs, (unsigned int)COPY_BUF_SIZE, source_dev,
      destination_dev, last_errno, speed, avg_mbps, instant_speed, instant_mbps, eta) != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}

static int
transfer_stats_handler(const http_request_t *req) {
  long elapsed_ms, recv_ms, write_ms, sync_ms;
  unsigned long bytes, bytes_received, declared_bytes, destination_dev;
  unsigned int sync_count;
  int error_code, buffer_aligned;
  char upload_id[sizeof(g_upload.upload_id)];
  char path[sizeof(g_upload.path)];
  bfpilot_download_stats_t download;

  pthread_mutex_lock(&g_upload.lock);
  elapsed_ms = g_upload.elapsed_ms;
  bytes = g_upload.bytes;
  bytes_received = g_upload.bytes_received;
  declared_bytes = g_upload.declared_bytes;
  destination_dev = g_upload.destination_dev;
  error_code = g_upload.error_code;
  recv_ms = g_upload.recv_ms;
  write_ms = g_upload.write_ms;
  sync_ms = g_upload.sync_ms;
  sync_count = g_upload.sync_count;
  buffer_aligned = g_upload.buffer_aligned;
  memcpy(upload_id, g_upload.upload_id, sizeof(upload_id));
  snprintf(path, sizeof(path), "%s", g_upload.path);
  pthread_mutex_unlock(&g_upload.lock);
  memset(&download, 0, sizeof(download));
  bfpilot_fs_get_download_stats(&download);

  json_buf_t b = {0};
  double mbps = elapsed_ms > 0 ?
      ((double)bytes * 1000.0 / (double)elapsed_ms) / (1024.0 * 1024.0) : 0.0;
  if(json_append(&b, "{\"ok\":true,\"bufferSize\":") != 0 ||
     json_appendf(&b, "%u,\"lastUpload\":{\"path\":",
                  (unsigned int)UPLOAD_BUF_SIZE) != 0 ||
     json_string(&b, path) != 0 ||
     json_append(&b, ",\"uploadId\":") != 0 ||
     json_string(&b, upload_id) != 0 ||
     json_appendf(&b,
                  ",\"bytes\":%lu,\"receivedBytes\":%lu,\"declaredBytes\":%lu,"
                  "\"elapsedMs\":%ld,\"averageMBps\":%.2f,"
                  "\"recvMs\":%ld,\"writeMs\":%ld,\"syncMs\":%ld,"
                  "\"syncCount\":%u,\"bufferAligned\":%s,"
                  "\"destinationDev\":%lu,\"errno\":%d},"
                  "\"lastDownload\":{\"path\":",
                  bytes, bytes_received, declared_bytes, elapsed_ms, mbps, recv_ms, write_ms, sync_ms,
                  sync_count, buffer_aligned ? "true" : "false",
                  destination_dev, error_code) != 0 ||
     json_string(&b, download.path) != 0 ||
     json_appendf(&b,
                  ",\"bytes\":%lu,\"elapsedMs\":%ld,"
                  "\"averageMBps\":%.2f,\"readMs\":%ld,\"sendMs\":%ld,"
                  "\"sourceDev\":%lu,\"bufferSize\":%u,"
                  "\"bufferAligned\":%s,\"mode\":\"buffered-sequential\","
                  "\"errno\":%d}}",
                  download.bytes, download.elapsed_ms,
                  download.elapsed_ms > 0
                      ? ((double)download.bytes * 1000.0 /
                         (double)download.elapsed_ms) / (1024.0 * 1024.0)
                      : 0.0,
                  download.read_ms, download.send_ms, download.source_dev,
                  download.buffer_size,
                  download.buffer_aligned ? "true" : "false",
                  download.error_code) != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}


static int
read_request_body(const http_request_t *req, const char *initial_data,
                  size_t initial_size, size_t content_size,
                  size_t max_size, char **out) {
  if(content_size > max_size) {
    drain_body(req->fd, initial_size, content_size);
    errno = EFBIG;
    return -1;
  }
  char *body = calloc(1, content_size + 1);
  if(!body) {
    drain_body(req->fd, initial_size, content_size);
    return -1;
  }
  if(initial_size > content_size) initial_size = content_size;
  if(initial_size > 0) memcpy(body, initial_data, initial_size);

  size_t used = initial_size;
  while(used < content_size) {
    ssize_t n = recv(req->fd, body + used, content_size - used, 0);
    if(n < 0) {
      if(errno == EINTR) continue;
      free(body);
      return -1;
    }
    if(n == 0) {
      free(body);
      errno = ECONNRESET;
      return -1;
    }
    used += (size_t)n;
  }
  body[content_size] = 0;
  *out = body;
  return 0;
}


static int form_get_arg(const char *body, const char *name, char *out, size_t out_size) {
  return bfpilot_form_arg(body, name, out, out_size);
}

static int optional_form_arg(const char *body, const char *name, char *out, size_t size) {
  errno = 0;
  return form_get_arg(body, name, out, size) || !errno;
}

#ifdef BFPILOT_ENABLE_NET_READ
static int net_action_request(const http_request_t *req, const char *url, char *body) {
  bfpilot_net_record_t record = {0};
  int save = !strcmp(url, "/api/fs/net/save");
  int valid = optional_form_arg(body, "id", record.id, sizeof(record.id));
  int rc = -EINVAL;
  if(save) {
    char keep[2] = "";
    valid = valid && form_get_arg(body, "protocol", record.protocol, sizeof(record.protocol)) &&
      form_get_arg(body, "server", record.server, sizeof(record.server)) &&
      form_get_arg(body, "base", record.base, sizeof(record.base)) &&
      form_get_arg(body, "label", record.label, sizeof(record.label)) &&
      optional_form_arg(body, "user", record.user, sizeof(record.user)) &&
      optional_form_arg(body, "password", record.password, sizeof(record.password)) &&
      optional_form_arg(body, "keepPassword", keep, sizeof(keep)) &&
      (!keep[0] || !strcmp(keep, "0") || !strcmp(keep, "1"));
    if(valid) rc = bfpilot_net_record_save(&record, keep[0] == '1');
  } else if(valid) {
    rc = bfpilot_net_record_remove(record.id);
  }

  char id[sizeof(record.id)];
  memcpy(id, record.id, sizeof(id));
  bfpilot_net_record_clear(&record);
  volatile unsigned char *bytes = (unsigned char *)body;
  for(size_t i = 0; bytes[i]; ++i) bytes[i] = 0;
  free(body);
  if(rc) return serve_error(req, net_http_status(rc), strerror(-rc));
  if(!save) return websrv_send_text(req->fd, 200, "application/json", "{\"ok\":true}");
  char response[128];
  snprintf(response, sizeof(response), "{\"ok\":true,\"id\":\"%s\",\"path\":\"/net/%s\"}", id, id);
  return websrv_send_text(req->fd, 200, "application/json", response);
}
#endif


static void
download_free_paths(char **paths, size_t count) {
  if(!paths) return;
  for(size_t i = 0; i < count; i++) free(paths[i]);
  free(paths);
}


static int
hex_digit_value(unsigned char c) {
  if(c >= '0' && c <= '9') return (int)(c - '0');
  if(c >= 'a' && c <= 'f') return (int)(c - 'a') + 10;
  if(c >= 'A' && c <= 'F') return (int)(c - 'A') + 10;
  return -1;
}


static int
form_component_decode(const char *input, size_t input_size,
                      char *output, size_t output_size) {
  size_t used = 0;
  if(!output || output_size == 0) return -1;
  for(size_t i = 0; i < input_size; i++) {
    unsigned char c = (unsigned char)input[i];
    if(c == '+') {
      c = ' ';
    } else if(c == '%') {
      if(i + 2 >= input_size) return -1;
      int high = hex_digit_value((unsigned char)input[i + 1]);
      int low = hex_digit_value((unsigned char)input[i + 2]);
      if(high < 0 || low < 0) return -1;
      c = (unsigned char)((high << 4) | low);
      i += 2;
    }
    if(c == 0 || used + 1 >= output_size) return -1;
    output[used++] = (char)c;
  }
  output[used] = 0;
  return 0;
}


static int
download_collect_paths(const char *body, char ***paths_out,
                       size_t *count_out) {
  char **paths = NULL;
  size_t count = 0;
  const char *cursor = body ? body : "";

  while(*cursor) {
    const char *amp = strchr(cursor, '&');
    size_t pair_size = amp ? (size_t)(amp - cursor) : strlen(cursor);
    const char *eq = memchr(cursor, '=', pair_size);
    size_t key_size = eq ? (size_t)(eq - cursor) : pair_size;
    size_t value_size = eq ? pair_size - key_size - 1 : 0;
    char key[32];

    if(form_component_decode(cursor, key_size, key, sizeof(key)) != 0) {
      download_free_paths(paths, count);
      errno = EINVAL;
      return -1;
    }
    if(!strcmp(key, "path")) {
      char decoded[1024];
      char resolved[1024];
      struct stat st;
      int duplicate = 0;

       if(count >= BFPILOT_DOWNLOAD_MAX_PATHS || !eq || value_size == 0 ||
          form_component_decode(eq + 1, value_size, decoded,
                                sizeof(decoded)) != 0) {
         download_free_paths(paths, count);
         errno = count >= BFPILOT_DOWNLOAD_MAX_PATHS ? E2BIG : EINVAL;
         return -1;
       }
       int safe;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
       if(bfpilot_ntfs_path(decoded))
         safe = bfpilot_ntfs_root_length(decoded, 1) != 0;
       else
#endif
       {
         (void)bfpilot_path_decode_byte_tokens(decoded);
         safe = path_is_safe(decoded);
       }
       bfpilot_io_t *endpoint = NULL;
       int path_rc = -EINVAL;
       /* Resolve shares and remote connections through their own endpoint. */
       int resolved_rc = -EINVAL;
       if(safe) {
         if(bfpilot_io_virtual_path(decoded)) {
           resolved_rc = bfpilot_io_validate_virtual_path(decoded);
           if(!resolved_rc) snprintf(resolved, sizeof(resolved), "%s", decoded);
         } else resolved_rc = path_for_list(decoded, resolved, sizeof(resolved));
       }
       if(!resolved_rc) {
         path_rc = bfpilot_io_endpoint(resolved, &endpoint);
         if(!path_rc) path_rc = bfpilot_io_lstat(endpoint, resolved, &st);
         bfpilot_io_end(endpoint);
       }
       if(path_rc ||
         (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))) {
        download_free_paths(paths, count);
        errno = count >= BFPILOT_DOWNLOAD_MAX_PATHS ? E2BIG : EINVAL;
        return -1;
      }
      for(size_t i = 0; i < count; i++) {
        if(!strcmp(paths[i], resolved)) {
          duplicate = 1;
          break;
        }
      }
      if(!duplicate) {
        char **next = realloc(paths, (count + 1) * sizeof(*paths));
        if(!next) {
          download_free_paths(paths, count);
          errno = ENOMEM;
          return -1;
        }
        paths = next;
        paths[count] = strdup(resolved);
        if(!paths[count]) {
          download_free_paths(paths, count);
          errno = ENOMEM;
          return -1;
        }
        count++;
      }
    }
    if(!amp) break;
    cursor = amp + 1;
  }

  if(count == 0) {
    download_free_paths(paths, count);
    errno = EINVAL;
    return -1;
  }
  *paths_out = paths;
  *count_out = count;
  return 0;
}


int
transfer_pkg_install_request(const http_request_t *req,
                             const char *initial_data, size_t initial_size,
                             size_t content_size) {
  char *body = NULL;
  char **paths = NULL;
  size_t count = 0;
  char error[512];

  if(read_request_body(req, initial_data, initial_size, content_size,
                       BFPILOT_DOWNLOAD_FORM_MAX_SIZE, &body) != 0) {
    return serve_error(req, errno == EFBIG ? 413 : 500,
                       errno == EFBIG ? "PKG request is too large"
                                      : strerror(errno));
  }
  if(download_collect_paths(body, &paths, &count) != 0) {
    int saved_errno = errno;
    free(body);
    return serve_error(req, saved_errno == E2BIG ? 413 : 400,
                       saved_errno == E2BIG ? "too many selected paths"
                                            : "invalid PKG selection");
  }
  char retry_ack[BFPILOT_PKG_QUEUE_ID_CAPACITY] = "";
  (void)form_get_arg(body, "retryAck", retry_ack, sizeof(retry_ack));
  free(body);

  bfpilot_pkg_admission_t admission;
  int rc = bfpilot_pkg_install_start((const char *const *)paths, count,
                                     retry_ack, &admission, error, sizeof(error));
  download_free_paths(paths, count);
  char response[192];
  if(rc == -EALREADY) {
    int length = snprintf(response, sizeof(response),
        "{\"ok\":false,\"retryQueueId\":\"%s\","
        "\"error\":\"A previous PKG submission is unconfirmed\"}", admission.id);
    return length < 0 || (size_t)length >= sizeof(response) ? -1 :
        websrv_send(req->fd, 409, "application/json", response, (size_t)length);
  }
  if(rc != 0) {
    int status = rc == -EINVAL || rc == -ENAMETOOLONG || rc == -ENOTSUP ? 400 :
                 rc == -EBUSY || rc == -E2BIG || rc == -ESTALE ? 409 :
                 rc == -ENOENT ? 404 :
                 rc == -ECONNREFUSED || rc == -ENETUNREACH ||
                 rc == -ETIMEDOUT ? 503 : 500;
    const char *message = rc == -ESTALE ? "A new package queue replaced these results" :
                          rc == -E2BIG ? "The package queue cannot accept more items" :
                          "PKG install failed";
    return serve_error(req, status, error[0] ? error : message);
  }

  int length = snprintf(response, sizeof(response),
                        "{\"ok\":true,\"state\":\"queued\","
                        "\"packageCount\":%lu,\"added\":%lu,\"queueId\":\"%s\"}",
                        (unsigned long)admission.count,
                        (unsigned long)admission.added, admission.id);
  return length < 0 || (size_t)length >= sizeof(response) ? -1 :
      websrv_send(req->fd, 202, "application/json", response,
                  (size_t)length);
}


int
transfer_download_prepare_request(const http_request_t *req,
                                  const char *initial_data,
                                  size_t initial_size,
                                  size_t content_size) {
  char *body = NULL;
  char **paths = NULL;
  size_t count = 0;
  unsigned long id;

  (void)download_expire_pending();

  if(read_request_body(req, initial_data, initial_size, content_size,
                       BFPILOT_DOWNLOAD_FORM_MAX_SIZE, &body) != 0) {
    return serve_error(req, errno == EFBIG ? 413 : 500,
                       errno == EFBIG ? "download request is too large"
                                      : strerror(errno));
  }
  if(download_collect_paths(body, &paths, &count) != 0) {
    int saved_errno = errno;
    free(body);
    return serve_error(req, saved_errno == E2BIG ? 413 : 400,
                       saved_errno == E2BIG ? "too many selected paths"
                                            : "invalid download selection");
  }
  free(body);

  if(!job_begin("download")) {
    download_free_paths(paths, count);
    return serve_error(req, 409,
                       "another file-manager job is already running");
  }

  /* Once stored, a cancel from another client can free the list. */
  char first[sizeof(g_job.source)];
  snprintf(first, sizeof(first), "%s%s", paths[0], count > 1 ? " ..." : "");
  pthread_mutex_lock(&g_download.lock);
  download_free_paths(g_download.paths, g_download.path_count);
  g_download.paths = paths;
  g_download.path_count = count;
  g_download.id = g_download.next_id++;
  if(g_download.next_id == 0) g_download.next_id = 1;
  g_download.started = 0;
  g_download.prepared_at = time(NULL);
  id = g_download.id;
  pthread_mutex_unlock(&g_download.lock);

  pthread_mutex_lock(&g_job.lock);
  snprintf(g_job.source, sizeof(g_job.source), "%s", first);
  snprintf(g_job.current, sizeof(g_job.current), "%s", "waiting for browser");
  pthread_mutex_unlock(&g_job.lock);

  bfpilot_log("download prepared id=%lu selections=%lu first=%s",
              id, (unsigned long)count, first);
  char response[160];
  int n = snprintf(response, sizeof(response),
                   "{\"ok\":true,\"id\":%lu,\"count\":%lu}",
                   id, (unsigned long)count);
  if(n < 0 || (size_t)n >= sizeof(response)) {
    errno = EOVERFLOW;
    job_end(-1, "download response overflow");
    return -1;
  }
  return websrv_send(req->fd, 200, "application/json", response, (size_t)n);
}


static int
download_take_request(unsigned long id, char ***paths_out,
                      size_t *count_out) {
  int ok = 0;
  (void)download_expire_pending();
  pthread_mutex_lock(&g_download.lock);
  if(g_download.paths && g_download.id == id && !g_download.started) {
    g_download.started = 1;
    *paths_out = g_download.paths;
    *count_out = g_download.path_count;
    g_download.paths = NULL;
    g_download.path_count = 0;
    g_download.prepared_at = 0;
    ok = 1;
  }
  pthread_mutex_unlock(&g_download.lock);
  return ok;
}


static int
download_cancel_pending(void) {
  char **paths = NULL;
  size_t count = 0;

  pthread_mutex_lock(&g_download.lock);
  if(g_download.paths && !g_download.started) {
    paths = g_download.paths;
    count = g_download.path_count;
    g_download.paths = NULL;
    g_download.path_count = 0;
    g_download.id = 0;
    g_download.prepared_at = 0;
  }
  pthread_mutex_unlock(&g_download.lock);
  if(!paths) return 0;

  download_free_paths(paths, count);
  errno = ECANCELED;
  job_end(-1, "cancelled before download started");
  return 1;
}


struct tar_seen_entry {
  dev_t dev;
  ino_t ino;
};

struct tar_seen_set {
  struct tar_seen_entry *items;
  size_t count;
  size_t capacity;
};

static int
tar_seen_add(struct tar_seen_set *seen, const struct stat *st) {
  for(size_t i = 0; i < seen->count; i++) {
    if(seen->items[i].dev == st->st_dev &&
       seen->items[i].ino == st->st_ino) return 0;
  }
  if(seen->count == seen->capacity) {
    size_t next_capacity = seen->capacity ? seen->capacity * 2 : 128;
    struct tar_seen_entry *next = realloc(
        seen->items, next_capacity * sizeof(*next));
    if(!next) return -1;
    seen->items = next;
    seen->capacity = next_capacity;
  }
  seen->items[seen->count].dev = st->st_dev;
  seen->items[seen->count].ino = st->st_ino;
  seen->count++;
  return 1;
}


static int
download_count_path(const char *path, dev_t root_dev, unsigned depth,
                    struct tar_seen_set *seen, unsigned long long *bytes,
                    long *items) {
  struct stat st;
  if(depth > BFPILOT_FS_MAX_DEPTH) {
    errno = ELOOP;
    return -1;
  }
  if(job_cancelled()) {
    errno = ECANCELED;
    return -1;
  }
  if(lstat(path, &st) != 0) return -1;
  if(st.st_dev != root_dev) {
    bfpilot_log("download scan stopped at mount boundary path=%s root_dev=%lu child_dev=%lu",
                path, (unsigned long)root_dev, (unsigned long)st.st_dev);
    return 0;
  }
  if(S_ISREG(st.st_mode)) {
    if(st.st_size < 0 ||
       *bytes > ULLONG_MAX - (unsigned long long)st.st_size) {
      errno = EOVERFLOW;
      return -1;
    }
    *bytes += (unsigned long long)st.st_size;
    (*items)++;
    return 0;
  }
  if(!S_ISDIR(st.st_mode)) {
    if(depth == 0) {
      errno = ESTALE;
      return -1;
    }
    return 0;
  }

  int added = tar_seen_add(seen, &st);
  if(added < 0) {
    errno = ENOMEM;
    return -1;
  }
  if(added == 0) return 0;
  (*items)++;
  DIR *dir = opendir(path);
  if(!dir) return -1;
  struct stat opened;
  int dir_fd = dirfd(dir);
  if(dir_fd < 0 || fstat(dir_fd, &opened) != 0) {
    int saved_errno = errno;
    closedir(dir);
    errno = saved_errno;
    return -1;
  }
  if(opened.st_dev != st.st_dev || opened.st_ino != st.st_ino) {
    closedir(dir);
    errno = ESTALE;
    return -1;
  }

  int rc = 0;
  int saved_errno = 0;
  for(;;) {
    errno = 0;
    struct dirent *entry = readdir(dir);
    if(!entry) {
      if(errno) {
        saved_errno = errno;
        rc = -1;
      }
      break;
    }
    if(!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
    size_t need = strlen(path) + strlen(entry->d_name) + 2;
    char *child = malloc(need);
    if(!child) {
      saved_errno = ENOMEM;
      rc = -1;
      break;
    }
    snprintf(child, need, "%s%s%s", path,
             path[strlen(path) - 1] == '/' ? "" : "/", entry->d_name);
    if(download_count_path(child, root_dev, depth + 1, seen, bytes,
                           items) != 0) {
      saved_errno = errno;
      free(child);
      rc = -1;
      break;
    }
    free(child);
  }
  if(closedir(dir) != 0 && rc == 0) {
    saved_errno = errno;
    rc = -1;
  }
  if(rc != 0) errno = saved_errno;
  return rc;
}


static int
tar_put_number(unsigned char *field, size_t size, unsigned long long value) {
  unsigned long long max_octal = 0;
  if(size < 2) return -1;
  for(size_t i = 0; i < size - 1; i++) {
    if(max_octal > (ULLONG_MAX - 7) / 8) {
      max_octal = ULLONG_MAX;
      break;
    }
    max_octal = max_octal * 8 + 7;
  }
  memset(field, 0, size);
  if(value <= max_octal) {
    for(size_t i = size - 1; i > 0; i--) {
      field[i - 1] = (unsigned char)('0' + (value & 7));
      value >>= 3;
    }
    return 0;
  }
  for(size_t i = 0; i < size; i++) {
    field[size - 1 - i] = (unsigned char)(value & 0xff);
    value >>= 8;
  }
  if(value != 0) return -1;
  field[0] |= 0x80;
  return 0;
}


static int
tar_split_ustar_name(const char *path, char name[100], char prefix[155]) {
  size_t length = strlen(path);
  memset(name, 0, 100);
  memset(prefix, 0, 155);
  if(length <= 100) {
    memcpy(name, path, length);
    return 0;
  }
  for(const char *slash = path + length; slash > path; slash--) {
    if(slash[-1] != '/') continue;
    size_t prefix_length = (size_t)(slash - 1 - path);
    size_t name_length = length - prefix_length - 1;
    if(prefix_length <= 155 && name_length > 0 && name_length <= 100) {
      memcpy(prefix, path, prefix_length);
      memcpy(name, slash, name_length);
      return 0;
    }
  }
  return -1;
}


static int
tar_make_header(unsigned char header[512], const char *name,
                const struct stat *st, char type, unsigned long long size) {
  char tar_name[100];
  char prefix[155];
  if(tar_split_ustar_name(name, tar_name, prefix) != 0) {
    const char *base = path_basename(name);
    size_t base_size = strlen(base);
    memset(tar_name, 0, sizeof(tar_name));
    memcpy(tar_name, base,
           base_size < sizeof(tar_name) ? base_size : sizeof(tar_name));
    memset(prefix, 0, sizeof(prefix));
  }

  memset(header, 0, 512);
  memcpy(header, tar_name, sizeof(tar_name));
  if(tar_put_number(header + 100, 8,
                    (unsigned long long)(st->st_mode & 07777)) != 0 ||
     tar_put_number(header + 108, 8, 0) != 0 ||
     tar_put_number(header + 116, 8, 0) != 0 ||
     tar_put_number(header + 124, 12, size) != 0 ||
     tar_put_number(header + 136, 12,
                    st->st_mtime > 0 ? (unsigned long long)st->st_mtime : 0) != 0) {
    errno = EOVERFLOW;
    return -1;
  }
  memset(header + 148, ' ', 8);
  header[156] = (unsigned char)type;
  memcpy(header + 257, "ustar", 5);
  header[262] = 0;
  memcpy(header + 263, "00", 2);
  memcpy(header + 345, prefix, sizeof(prefix));

  unsigned int checksum = 0;
  for(size_t i = 0; i < 512; i++) checksum += header[i];
  snprintf((char *)header + 148, 8, "%06o", checksum);
  header[154] = 0;
  header[155] = ' ';
  return 0;
}


static int
tar_send_chunk(const http_request_t *req, const void *data, size_t size) {
  if(job_cancelled()) {
    errno = ECANCELED;
    return -1;
  }
  return websrv_write_chunk(req->fd, data, size);
}


static int
tar_send_zeros(const http_request_t *req, size_t size) {
  static const unsigned char zeros[512] = {0};
  while(size > 0) {
    size_t part = size < sizeof(zeros) ? size : sizeof(zeros);
    if(tar_send_chunk(req, zeros, part) != 0) return -1;
    size -= part;
  }
  return 0;
}


static int
tar_send_header(const http_request_t *req, const char *name,
                const struct stat *st, char type, unsigned long long size) {
  unsigned char header[512];
  char fit_name[100];
  char fit_prefix[155];
  if(tar_split_ustar_name(name, fit_name, fit_prefix) != 0) {
    struct stat long_st = *st;
    const char longlink_name[] = "././@LongLink";
    size_t long_size = strlen(name) + 1;
    if(tar_make_header(header, longlink_name, &long_st, 'L',
                       (unsigned long long)long_size) != 0 ||
       tar_send_chunk(req, header, sizeof(header)) != 0 ||
       tar_send_chunk(req, name, long_size) != 0 ||
       tar_send_zeros(req, (512 - (long_size % 512)) % 512) != 0) {
      return -1;
    }
  }
  if(tar_make_header(header, name, st, type, size) != 0) return -1;
  return tar_send_chunk(req, header, sizeof(header));
}


static int
download_open_regular(const char *path, const struct stat *expected) {
  int flags = O_RDONLY;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  int fd = open(path, flags);
  if(fd < 0) return -1;
  struct stat opened;
  if(fstat(fd, &opened) != 0) {
    int saved_errno = errno;
    close(fd);
    errno = saved_errno;
    return -1;
  }
  if(!S_ISREG(opened.st_mode) || opened.st_dev != expected->st_dev ||
     opened.st_ino != expected->st_ino) {
    close(fd);
    errno = ESTALE;
    return -1;
  }
  return fd;
}


static int
tar_stream_path(const http_request_t *req, const char *path,
                const char *archive_name, dev_t root_dev, unsigned depth,
                struct tar_seen_set *seen, unsigned char *buffer,
                size_t buffer_size) {
  struct stat st;
  if(depth > BFPILOT_FS_MAX_DEPTH) {
    errno = ELOOP;
    return -1;
  }
  if(job_cancelled()) {
    errno = ECANCELED;
    return -1;
  }
  if(lstat(path, &st) != 0) return -1;
  if(st.st_dev != root_dev) return 0;
  if(S_ISREG(st.st_mode)) {
    if(st.st_size < 0) {
      errno = EOVERFLOW;
      return -1;
    }
    if(tar_send_header(req, archive_name, &st, '0',
                       (unsigned long long)st.st_size) != 0) return -1;
    int fd = download_open_regular(path, &st);
    if(fd < 0) return -1;
    job_set_current(path);
    unsigned long long remaining = (unsigned long long)st.st_size;
    int rc = 0;
    int saved_errno = 0;
    while(remaining > 0) {
      size_t wanted = remaining < buffer_size ? (size_t)remaining : buffer_size;
      ssize_t got = read(fd, buffer, wanted);
      if(got < 0) {
        if(errno == EINTR) continue;
        saved_errno = errno;
        rc = -1;
        break;
      }
      if(got == 0) {
        saved_errno = EIO;
        rc = -1;
        break;
      }
      atomic_fetch_add(&g_job.read_bytes, (long)got);
      if(tar_send_chunk(req, buffer, (size_t)got) != 0) {
        saved_errno = errno ? errno : EPIPE;
        rc = -1;
        break;
      }
      remaining -= (unsigned long long)got;
      atomic_fetch_add(&g_job.copied_bytes, (long)got);
      atomic_fetch_add(&g_job.written_bytes, (long)got);
    }
    if(close(fd) != 0 && rc == 0) {
      saved_errno = errno;
      rc = -1;
    }
    if(rc == 0 && tar_send_zeros(req,
        (size_t)((512 - ((unsigned long long)st.st_size % 512)) % 512)) != 0) {
      saved_errno = errno ? errno : EPIPE;
      rc = -1;
    }
    if(rc == 0) atomic_fetch_add(&g_job.done_files, 1);
    if(rc != 0) errno = saved_errno;
    return rc;
  }
  if(!S_ISDIR(st.st_mode)) {
    if(depth == 0) {
      errno = ESTALE;
      return -1;
    }
    return 0;
  }

  int added = tar_seen_add(seen, &st);
  if(added < 0) {
    errno = ENOMEM;
    return -1;
  }
  if(added == 0) return 0;

  size_t name_length = strlen(archive_name);
  char *dir_name = malloc(name_length + 2);
  if(!dir_name) return -1;
  memcpy(dir_name, archive_name, name_length);
  if(name_length == 0 || archive_name[name_length - 1] != '/') {
    dir_name[name_length++] = '/';
  }
  dir_name[name_length] = 0;
  if(tar_send_header(req, dir_name, &st, '5', 0) != 0) {
    free(dir_name);
    return -1;
  }
  atomic_fetch_add(&g_job.done_files, 1);
  free(dir_name);

  DIR *dir = opendir(path);
  if(!dir) return -1;
  struct stat opened;
  int dir_fd = dirfd(dir);
  if(dir_fd < 0 || fstat(dir_fd, &opened) != 0) {
    int saved_errno = errno;
    closedir(dir);
    errno = saved_errno;
    return -1;
  }
  if(opened.st_dev != st.st_dev || opened.st_ino != st.st_ino) {
    closedir(dir);
    errno = ESTALE;
    return -1;
  }

  int rc = 0;
  int saved_errno = 0;
  for(;;) {
    errno = 0;
    struct dirent *entry = readdir(dir);
    if(!entry) {
      if(errno) {
        saved_errno = errno;
        rc = -1;
      }
      break;
    }
    if(!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
    size_t child_size = strlen(path) + strlen(entry->d_name) + 2;
    size_t name_size = strlen(archive_name) + strlen(entry->d_name) + 2;
    char *child = malloc(child_size);
    char *child_name = malloc(name_size);
    if(!child || !child_name) {
      free(child);
      free(child_name);
      saved_errno = ENOMEM;
      rc = -1;
      break;
    }
    snprintf(child, child_size, "%s%s%s", path,
             path[strlen(path) - 1] == '/' ? "" : "/", entry->d_name);
    snprintf(child_name, name_size, "%s%s%s", archive_name,
             archive_name[strlen(archive_name) - 1] == '/' ? "" : "/",
             entry->d_name);
    if(tar_stream_path(req, child, child_name, root_dev, depth + 1,
                       seen, buffer, buffer_size) != 0) {
      saved_errno = errno;
      free(child);
      free(child_name);
      rc = -1;
      break;
    }
    free(child);
    free(child_name);
  }
  if(closedir(dir) != 0 && rc == 0) {
    saved_errno = errno;
    rc = -1;
  }
  if(rc != 0) errno = saved_errno;
  return rc;
}


static void
download_header_filename(const char *name, char *extra, size_t extra_size) {
  static const char hex[] = "0123456789ABCDEF";
  char quoted[260];
  char encoded[780];
  size_t q = 0, e = 0;
  const unsigned char *p = (const unsigned char *)(name ? name : "download");
  while(*p && q + 1 < sizeof(quoted) && e + 3 < sizeof(encoded)) {
    unsigned char c = *p++;
    quoted[q++] = (c < 0x20 || c == 0x7f || c == '"' || c == '\\')
                    ? '_' : (char)c;
    if((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
       (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_') {
      encoded[e++] = (char)c;
    } else {
      encoded[e++] = '%';
      encoded[e++] = hex[c >> 4];
      encoded[e++] = hex[c & 15];
    }
  }
  quoted[q] = 0;
  encoded[e] = 0;
  snprintf(extra, extra_size,
           "Content-Disposition: attachment; filename=\"%s\"; "
           "filename*=UTF-8''%s\r\n",
           quoted, encoded);
}


static char **
download_root_names(char **paths, size_t count) {
  char **names = calloc(count, sizeof(*names));
  if(!names) return NULL;
  for(size_t i = 0; i < count; i++) {
    const char *base = path_basename(paths[i]);
    if(!base || !base[0] || !strcmp(base, "/")) base = "root";
    size_t suffix = 1;
    char candidate[1024];
    snprintf(candidate, sizeof(candidate), "%s", base);
    for(;;) {
      int unique = 1;
      for(size_t j = 0; j < i; j++) {
        if(!strcmp(names[j], candidate)) {
          unique = 0;
          break;
        }
      }
      if(unique) break;
      suffix++;
      snprintf(candidate, sizeof(candidate), "%.*s-%lu",
               980, base, (unsigned long)suffix);
    }
    names[i] = strdup(candidate);
    if(!names[i]) {
      download_free_paths(names, i);
      return NULL;
    }
  }
  return names;
}


static int
download_stream_regular(const http_request_t *req, const char *path,
                        const struct stat *st, unsigned char *buffer,
                        size_t buffer_size) {
  char extra[1200];
  download_header_filename(path_basename(path), extra, sizeof(extra));
  websrv_conn_set_keep_alive(0);
  if(websrv_send_headers(req->fd, 200, "application/octet-stream",
                         (size_t)st->st_size, extra) != 0) return -1;
  int fd = download_open_regular(path, st);
  if(fd < 0) return -1;
  job_set_current(path);
  unsigned long long remaining = (unsigned long long)st->st_size;
  int rc = 0;
  int saved_errno = 0;
  while(remaining > 0) {
    if(job_cancelled()) {
      saved_errno = ECANCELED;
      rc = -1;
      break;
    }
    size_t wanted = remaining < buffer_size ? (size_t)remaining : buffer_size;
    ssize_t got = read(fd, buffer, wanted);
    if(got < 0) {
      if(errno == EINTR) continue;
      saved_errno = errno;
      rc = -1;
      break;
    }
    if(got == 0) {
      saved_errno = EIO;
      rc = -1;
      break;
    }
    atomic_fetch_add(&g_job.read_bytes, (long)got);
    if(websrv_write_all(req->fd, buffer, (size_t)got) != 0) {
      saved_errno = errno ? errno : EPIPE;
      rc = -1;
      break;
    }
    remaining -= (unsigned long long)got;
    atomic_fetch_add(&g_job.copied_bytes, (long)got);
    atomic_fetch_add(&g_job.written_bytes, (long)got);
  }
  if(close(fd) != 0 && rc == 0) {
    saved_errno = errno;
    rc = -1;
  }
  if(rc == 0) atomic_store(&g_job.done_files, 1);
  if(rc != 0) errno = saved_errno;
  return rc;
}


#include "remote_download.inc"
#include "batch_jobs.inc"

static int
download_stream_request(const http_request_t *req) {
  char id_text[32];
  char *end = NULL;
  char **paths = NULL;
  char **root_names = NULL;
  size_t count = 0;
  unsigned long id;
  struct stat first;
  int aligned = 0;
  unsigned char *buffer = NULL;
  int rc = -1;
  int saved_errno = 0;

  if(strcmp(req->method, "GET") != 0) {
    return serve_error(req, 405, "download requires GET");
  }
  if(!websrv_get_query_arg(req, "id", id_text, sizeof(id_text))) {
    return serve_error(req, 400, "missing download id");
  }
  errno = 0;
  id = strtoul(id_text, &end, 10);
  if(errno || !end || *end || id == 0 ||
     !download_take_request(id, &paths, &count)) {
    return serve_error(req, 404, "download request not found or already used");
  }

  buffer = alloc_aligned_io_buffer(BFPILOT_DOWNLOAD_BUF_SIZE, &aligned);
  if(!buffer) {
    saved_errno = ENOMEM;
    goto done;
  }

  for(size_t i = 0; i < count; i++) {
    if(bfpilot_io_virtual_path(paths[i])) {
      rc = remote_download_request(req, paths, count, buffer);
      saved_errno = rc ? (errno ? errno : EIO) : 0;
      goto done;
    }
  }

  if(count == 1 && lstat(paths[0], &first) == 0 && S_ISREG(first.st_mode)) {
    if(first.st_size < 0 || (uintmax_t)first.st_size > (uintmax_t)SIZE_MAX) {
      saved_errno = EOVERFLOW;
      goto done;
    }
    atomic_store(&g_job.total_bytes, (long)first.st_size);
    atomic_store(&g_job.total_files, 1);
    rc = download_stream_regular(req, paths[0], &first, buffer,
                                 BFPILOT_DOWNLOAD_BUF_SIZE);
    saved_errno = rc == 0 ? 0 : (errno ? errno : EIO);
    goto done;
  }

  root_names = download_root_names(paths, count);
  if(!root_names) {
    saved_errno = ENOMEM;
    goto done;
  }

  {
    struct tar_seen_set count_seen = {0};
    unsigned long long total_bytes = 0;
    long total_items = 0;
    job_set_current("preparing download");
    for(size_t i = 0; i < count; i++) {
      struct stat root_st;
      if(lstat(paths[i], &root_st) != 0 ||
         download_count_path(paths[i], root_st.st_dev, 0, &count_seen,
                             &total_bytes, &total_items) != 0) {
        saved_errno = errno ? errno : EIO;
        free(count_seen.items);
        goto done;
      }
    }
    free(count_seen.items);
    if(total_bytes > (unsigned long long)LONG_MAX || total_items > INT_MAX) {
      saved_errno = EOVERFLOW;
      goto done;
    }
    atomic_store(&g_job.total_bytes, (long)total_bytes);
    atomic_store(&g_job.total_files, (int)total_items);
  }

  {
    char archive_name[320];
    char extra[1200];
    if(count == 1) {
      snprintf(archive_name, sizeof(archive_name), "%.*s.tar",
               280, root_names[0]);
    } else {
      snprintf(archive_name, sizeof(archive_name), "%s", "bfpilot-download.tar");
    }
    download_header_filename(archive_name, extra, sizeof(extra));
    websrv_conn_set_keep_alive(0);
    if(websrv_send_chunked_headers(req->fd, 200, "application/x-tar",
                                   extra) != 0) {
      saved_errno = errno ? errno : EPIPE;
      goto done;
    }

    struct tar_seen_set stream_seen = {0};
    rc = 0;
    for(size_t i = 0; i < count; i++) {
      struct stat root_st;
      if(lstat(paths[i], &root_st) != 0 ||
         tar_stream_path(req, paths[i], root_names[i], root_st.st_dev, 0,
                         &stream_seen, buffer,
                         BFPILOT_DOWNLOAD_BUF_SIZE) != 0) {
        saved_errno = errno ? errno : EIO;
        rc = -1;
        break;
      }
    }
    free(stream_seen.items);
    if(rc == 0 &&
       (tar_send_zeros(req, 1024) != 0 ||
        websrv_write_chunk_end(req->fd) != 0)) {
      saved_errno = errno ? errno : EPIPE;
      rc = -1;
    }
  }

done:
  free(buffer);
  download_free_paths(root_names, count);
  download_free_paths(paths, count);
  if(rc == 0) {
    bfpilot_log("download completed id=%lu selections=%lu aligned=%d",
                id, (unsigned long)count, aligned);
    job_end(0, NULL);
    return 0;
  }
  errno = saved_errno ? saved_errno : EIO;
  bfpilot_log("download failed id=%lu selections=%lu errno=%d aligned=%d",
              id, (unsigned long)count, errno, aligned);
  job_end(-1, errno == ECANCELED ? "download cancelled" : strerror(errno));
  return -1;
}


#ifdef BFPILOT_ENABLE_NET_READ
static int ftp_rename_request(const http_request_t *req, const char *body) {
  char src[1024], dst[1024], replace[8];
  if(!form_get_arg(body, "src", src, sizeof(src)) ||
     !form_get_arg(body, "dst", dst, sizeof(dst)) ||
     !path_is_safe(src) || !path_is_safe(dst) ||
     !bfpilot_io_network_path(src) || !bfpilot_io_network_path(dst))
    return serve_error(req, 400, "invalid FTP rename paths");
  const char *from_name = strrchr(src, '/');
  const char *to_name = strrchr(dst, '/');
  if(!from_name || !to_name || from_name - src != to_name - dst ||
     strncmp(src, dst, (size_t)(from_name - src)) ||
     !upload_segment_safe(from_name + 1) || !upload_segment_safe(to_name + 1) ||
     !strcmp(from_name, to_name))
    return serve_error(req, 400, "FTP rename requires a different name in the same folder");
  if(!form_get_arg(body, "replace", replace, sizeof(replace)) || strcmp(replace, "1"))
    return serve_error(req, 400, "FTP rename requires approval to replace the destination");
  if(!job_begin("rename"))
    return serve_error(req, 409, "another file-manager job is running");

  bfpilot_io_t *endpoint = NULL;
  int rc = bfpilot_io_endpoint(src, &endpoint);
  if(!rc) rc = bfpilot_io_ftp_rename_approved(endpoint, src, dst, 1, NULL);
  bfpilot_io_end(endpoint);
  if(rc) {
    const char *message = rc == -EINPROGRESS ?
        "FTP rename could not be confirmed. Refresh and check both names before trying again." :
        rc == -ENOENT ? "FTP server declined the rename or the name no longer exists" :
        rc == -ENOTSUP ? "FTP rename is unavailable on this connection" : strerror(-rc);
    job_end(-1, message);
    return serve_error(req, rc == -EINPROGRESS ? 502 : 409, message);
  }
  job_end(0, NULL);
  bfpilot_search_mark_stale("FTP rename");
  return websrv_send_text(req->fd, 200, "application/json", "{\"ok\":true}");
}
#endif

int
transfer_action_post_request(const http_request_t *req, const char *url,
                             const char *initial_data, size_t initial_size,
                             size_t content_size) {
  char *body = NULL;
  if(read_request_body(req, initial_data, initial_size, content_size,
                       BFPILOT_ACTION_FORM_MAX_SIZE, &body) != 0) {
    return serve_error(req, errno == EFBIG ? 413 : 500,
                       errno == EFBIG ? "action request is too large"
                                       : strerror(errno));
  }

#ifdef BFPILOT_ENABLE_NET_READ
  if(!strcmp(url, "/api/fs/net/save") || !strcmp(url, "/api/fs/net/remove"))
    return net_action_request(req, url, body);
  if(!strcmp(url, "/api/fs/ftp/rename")) {
    int result = ftp_rename_request(req, body);
    free(body);
    return result;
  }
#endif
  int rc;
  if(!strcmp(url,"/api/fs/smb/save") || !strcmp(url,"/api/fs/smb/remove")) {
    bfpilot_smb_record_t record={0};
    int valid=form_get_arg(body,"id",record.id,sizeof(record.id));
    if(!strcmp(url,"/api/fs/smb/remove"))rc=valid?bfpilot_smb_remove(record.id):-EINVAL;
    else {
      char dialect[8],encrypt[8],replace[8],allow_unsigned[8]="0";
      errno=0;
      int have_unsigned=form_get_arg(body,"allowUnsigned",allow_unsigned,sizeof(allow_unsigned));
      int optional_valid=have_unsigned||!errno;
      if(!have_unsigned)snprintf(allow_unsigned,sizeof(allow_unsigned),"0");
      valid=valid && optional_valid && form_get_arg(body,"label",record.label,sizeof(record.label)) &&
          form_get_arg(body,"server",record.server,sizeof(record.server)) &&
          form_get_arg(body,"user",record.user,sizeof(record.user)) &&
          form_get_arg(body,"domain",record.domain,sizeof(record.domain)) &&
          form_get_arg(body,"password",record.password,sizeof(record.password)) &&
          form_get_arg(body,"dialect",dialect,sizeof(dialect)) &&
          form_get_arg(body,"encrypt",encrypt,sizeof(encrypt)) &&
          form_get_arg(body,"replacePassword",replace,sizeof(replace));
      if(valid)valid=(!strcmp(dialect,"0")||!strcmp(dialect,"2")||!strcmp(dialect,"3")) &&
          (!strcmp(encrypt,"0")||!strcmp(encrypt,"1")) && (!strcmp(replace,"0")||!strcmp(replace,"1")) &&
          (!strcmp(allow_unsigned,"0")||!strcmp(allow_unsigned,"1")) &&
          !(atoi(encrypt)&&atoi(allow_unsigned));
      if(valid){record.dialect=atoi(dialect);record.encrypt=atoi(allow_unsigned)?2:atoi(encrypt);}
      rc=valid?bfpilot_smb_save(&record,atoi(replace)):-EINVAL;
    }
    free(body);memset(record.password,0,sizeof(record.password));
    if(rc)return serve_error(req,rc==-EINVAL?400:rc==-ENOENT?404:500,strerror(-rc));
    json_buf_t b={0};
    if(json_append(&b,"{\"ok\":true,\"id\":")!=0||json_string(&b,record.id)!=0||json_append(&b,"}")!=0){free(b.data);return -1;}
    return serve_owned(req,200,b.data,b.len);
  } else if(!strcmp(url, "/api/fs/copy") || !strcmp(url, "/api/fs/move")) {
    char src[1024], dst[1024], overwrite_text[16], revision[17] = {0};
    if(!form_get_arg(body, "src", src, sizeof(src)) ||
       !form_get_arg(body, "dst", dst, sizeof(dst))) {
      free(body);
      return serve_error(req, 400, "bad src/dst");
    }
    int overwrite = form_get_arg(body, "overwrite", overwrite_text,
                                 sizeof(overwrite_text))
                        ? atoi(overwrite_text)
                        : 0;
    errno = 0;
    if(!form_get_arg(body, "revision", revision, sizeof(revision)) && errno) {
      free(body);
      return serve_error(req, 400, "invalid WebDAV replacement revision");
    }
    char ftp_publish[2];
    if(!optional_form_arg(body, "ftpPublish", ftp_publish, sizeof(ftp_publish)) ||
       (*ftp_publish && strcmp(ftp_publish, "1"))) {
      free(body);
      return serve_error(req, 400, "invalid FTP publication approval");
    }
    char resume[2];
    if(!optional_form_arg(body, "resume", resume, sizeof(resume)) ||
       (*resume && strcmp(resume, "0") && strcmp(resume, "1"))) {
      free(body);
      return serve_error(req, 400, "Invalid resume choice");
    }
    char expected[ENTRY_STAMP] = "", approved[ENTRY_STAMP] = "";
    if(!optional_form_arg(body, "approved", approved, sizeof(approved)) ||
       !optional_form_arg(body, "expected", expected, sizeof(expected))) {
      free(body);
      return serve_error(req, 400, "Invalid selection");
    }
    rc = spawn_copy_or_move_values(req, !strcmp(url, "/api/fs/move"),
                                   src, dst, overwrite, revision, *ftp_publish != 0,
                                   *resume == '1' ? 1 : *resume == '0' ? -1 : 0, expected, approved);
  } else if(!strcmp(url, "/api/fs/delete")) {
    char path[1024], recursive_text[16];
    if(!form_get_arg(body, "path", path, sizeof(path))) {
      free(body);
      return serve_error(req, 400, "bad path");
    }
    int recursive = form_get_arg(body, "recursive", recursive_text,
                                 sizeof(recursive_text)) &&
                    strcmp(recursive_text, "0");
    char expected[ENTRY_STAMP] = "";
    rc = !optional_form_arg(body, "expected", expected, sizeof(expected))
       ? serve_error(req, 400, "Invalid selection")
       : delete_handler_values(req, path, recursive, expected);
  } else if(!strcmp(url, "/api/fs/chmod")) {
    char path[1024], mode_s[16], recursive_text[16];
    if(!form_get_arg(body, "path", path, sizeof(path)) ||
       !form_get_arg(body, "mode", mode_s, sizeof(mode_s))) {
      free(body);
      return serve_error(req, 400, "missing path or mode");
    }
    recursive_text[0] = 0;
    form_get_arg(body, "recursive", recursive_text, sizeof(recursive_text));
    char id[sizeof(chmod_id)] = "";
    form_get_arg(body, "chmodId", id, sizeof(id));
    char expected[ENTRY_STAMP] = "";
    rc = !optional_form_arg(body, "expected", expected, sizeof(expected))
       ? serve_error(req, 400, "invalid selection")
       : chmod_values(req, path, mode_s, recursive_text, id, expected);
    free(body);
    return rc;
  } else if(!strcmp(url, "/api/fs/launch") ||
             !strcmp(url, "/api/fs/launch-elf") ||
             !strcmp(url, "/api/launch-elf")) {
    char path[1024];
    if(!form_get_arg(body, "path", path, sizeof(path))) {
      free(body);
      return serve_error(req, 400, "missing path");
    }
    rc = bfpilot_launch_payload_path(path);
    if(rc != 0) {
      char resp[256];
      snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"launch failed\",\"errno\":%d}", -rc);
      free(body);
      return websrv_send_text(req->fd, 500, "application/json", resp);
    }
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    char note[160];
    if(strlen(base) > sizeof(note) - sizeof("sent  to elfldr"))
      base = "payload";
    snprintf(note, sizeof(note), "sent %.144s to elfldr", base);
    bfpilot_notify("BFpilot", note);
    json_buf_t response = {0};
    int response_rc = json_appendf(&response, "{\"ok\":true,\"port\":%d,\"path\":", BFPILOT_ELFLDR_PORT);
    if(response_rc == 0) response_rc = json_string(&response, path);
    if(response_rc == 0) response_rc = json_append(&response, "}");
    free(body);
    if(response_rc != 0) {
      free(response.data);
      return serve_error(req, 500, "could not format launch response");
    }
    return serve_owned(req, 200, response.data, response.len);
  } else {
    rc = serve_error(req, 404, "no such action endpoint");
  }
  free(body);
  return rc;
}


static int
text_extension_allowed(const char *path) {
  static const char *const extensions[] = {
    ".txt", ".ini", ".json", ".xml", ".cfg", ".log", ".sh", ".bat",
    ".py", ".c", ".cpp", ".h", ".hpp", ".html", ".htm", ".css",
    ".js", ".lua", ".md", ".csv", ".yaml", ".yml", ".conf", ".sql",
    ".shn"
  };
  const char *dot = strrchr(path ? path : "", '.');
  if(!dot) return 0;
  for(size_t i = 0; i < sizeof(extensions) / sizeof(extensions[0]); i++) {
    if(!strcasecmp(dot, extensions[i])) return 1;
  }
  return 0;
}


static int
valid_utf8_text(const unsigned char *data, size_t size) {
  size_t i = 0;
  while(i < size) {
    unsigned char c = data[i];
    if(c == 0) return 0; /* The JSON encoder and textarea are text-only. */
    if(c <= 0x7f) {
      i++;
      continue;
    }

    size_t continuation;
    unsigned int value;
    unsigned int minimum;
    if((c & 0xe0) == 0xc0) {
      continuation = 1;
      value = c & 0x1f;
      minimum = 0x80;
    } else if((c & 0xf0) == 0xe0) {
      continuation = 2;
      value = c & 0x0f;
      minimum = 0x800;
    } else if((c & 0xf8) == 0xf0) {
      continuation = 3;
      value = c & 0x07;
      minimum = 0x10000;
    } else {
      return 0;
    }
    if(i + continuation >= size) return 0;
    for(size_t j = 1; j <= continuation; j++) {
      unsigned char next = data[i + j];
      if((next & 0xc0) != 0x80) return 0;
      value = (value << 6) | (next & 0x3f);
    }
    if(value < minimum || value > 0x10ffff ||
       (value >= 0xd800 && value <= 0xdfff)) {
      return 0;
    }
    i += continuation + 1;
  }
  return 1;
}


static uint64_t
text_version_hash(const unsigned char *data, size_t size) {
  uint64_t hash = UINT64_C(14695981039346656037);
  for(size_t i = 0; i < size; i++) {
    hash ^= data[i];
    hash *= UINT64_C(1099511628211);
  }
  return hash;
}


#include "remote_text.inc"

static int
read_edit_text(const char *path, char **data_out, size_t *size_out,
               mode_t *mode_out, struct stat *identity_out) {
  if(bfpilot_io_virtual_path(path))
    return remote_text_read(path, data_out, size_out, mode_out, identity_out);
  struct stat path_st, st;
  if(lstat(path, &path_st) != 0) return -1;
  if(!S_ISREG(path_st.st_mode)) {
    errno = EINVAL;
    return -1;
  }
  int flags = O_RDONLY;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  int fd = open(path, flags);
  if(fd < 0) return -1;
  if(fstat(fd, &st) != 0) {
    int saved_errno = errno;
    close(fd);
    errno = saved_errno;
    return -1;
  }
  if(!S_ISREG(st.st_mode)) {
    close(fd);
    errno = EINVAL;
    return -1;
  }
  if(st.st_dev != path_st.st_dev || st.st_ino != path_st.st_ino) {
    close(fd);
    errno = EAGAIN;
    return -1;
  }
  if(st.st_size < 0 || (uintmax_t)st.st_size > BFPILOT_TEXT_MAX_SIZE) {
    close(fd);
    errno = EFBIG;
    return -1;
  }

  size_t capacity = (size_t)st.st_size;
  char *data = malloc(capacity + 1);
  if(!data) {
    close(fd);
    return -1;
  }
  size_t used = 0;
  while(used < capacity) {
    ssize_t count = read(fd, data + used, capacity - used);
    if(count < 0) {
      if(errno == EINTR) continue;
      int saved_errno = errno;
      free(data);
      close(fd);
      errno = saved_errno;
      return -1;
    }
    if(count == 0) break;
    used += (size_t)count;
  }
  if(used == capacity) {
    char extra;
    ssize_t count;
    do {
      count = read(fd, &extra, 1);
    } while(count < 0 && errno == EINTR);
    if(count > 0) {
      free(data);
      close(fd);
      errno = EAGAIN;
      return -1;
    }
    if(count < 0) {
      int saved_errno = errno;
      free(data);
      close(fd);
      errno = saved_errno;
      return -1;
    }
  }
  if(close(fd) != 0) {
    int saved_errno = errno;
    free(data);
    errno = saved_errno;
    return -1;
  }
  data[used] = 0;
  *data_out = data;
  *size_out = used;
  if(mode_out) *mode_out = st.st_mode;
  if(identity_out) *identity_out = st;
  return 0;
}


static int
write_edit_text_atomic(const char *path, const char *data, size_t size,
                       const struct stat *expected) {
  struct timespec now;
  char temp[1152];
  if(clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
    now.tv_sec = time(NULL);
    now.tv_nsec = 0;
  }
  int written = snprintf(temp, sizeof(temp), "%s.bfpilot-edit-%ld-%ld-%ld",
                         path, (long)getpid(), (long)now.tv_sec,
                         (long)now.tv_nsec);
  if(written < 0 || (size_t)written >= sizeof(temp)) {
    errno = ENAMETOOLONG;
    return -1;
  }

  int fd = open(temp, O_WRONLY | O_CREAT | O_EXCL, 0600);
  if(fd < 0) return -1;
  int rc = write_all_fd(fd, data, size);
  if(rc == 0 && fchmod(fd, expected->st_mode & 07777) != 0 &&
     errno != EOPNOTSUPP && errno != EPERM && errno != EINVAL &&
     errno != EROFS) {
    rc = -1;
  }
  if(rc == 0 && fsync(fd) != 0) rc = -1;
  int saved_errno = errno;
  if(close(fd) != 0 && rc == 0) {
    saved_errno = errno;
    rc = -1;
  }
  /* Another writer may have replaced or edited the original during fsync. */
  if(rc == 0) {
    struct stat current;
    if(lstat(path, &current)) {
      saved_errno = errno;
      rc = -1;
    } else if(!remote_identity(expected, &current, 1)) {
      saved_errno = EAGAIN;
      rc = -1;
    }
  }
  if(rc == 0 && rename(temp, path) != 0) {
    saved_errno = errno;
    rc = -1;
  }
  if(rc != 0) {
    (void)unlink(temp);
    errno = saved_errno ? saved_errno : EIO;
  }
  return rc;
}

typedef struct {
  char *data;
  size_t size;
  mode_t mode;
  struct stat identity;
  int writable;
  char version[24];
#ifdef BFPILOT_ENABLE_NET_READ
  bfpilot_io_t *network;
  int ftp;
  bfpilot_dav_text_version_t dav_version;
#endif
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  int ntfs;
#endif
} text_snapshot_t;

static void format_text_version(char version[24], const char *data, size_t size) {
  snprintf(version, 24, "%016llx",
           (unsigned long long)text_version_hash((const unsigned char *)data, size));
}

#ifdef BFPILOT_ENABLE_NET_READ
static void format_ftp_text_version(char version[24], const char *data, size_t size,
                                    uint64_t scope) {
  version[0] = 0;
  if (scope)
    snprintf(version, 24, "%016llx",
             (unsigned long long)(text_version_hash((const unsigned char *)data, size) ^ scope));
}

static void format_dav_text_version(char version[24], const char *data, size_t size,
                                    const bfpilot_dav_text_version_t *tag) {
  version[0] = 0;
  if (!tag->etag[0]) return;
  uint64_t hash = text_version_hash((const unsigned char *)data, size) ^ tag->scope;
  for (const unsigned char *p = (const unsigned char *)tag->etag; *p; ++p)
    hash = (hash ^ *p) * UINT64_C(1099511628211);
  snprintf(version, 24, "%016llx", (unsigned long long)hash);
}
#endif

/* Text paths: NTFS image members are checked against the image root,
 * everything else by the ordinary path rules. */
/* SMB, FTP and WebDAV shares and NTFS images: archives are read and written
 * on console storage only, and the user is told so. */
static int archive_remote_path(const char *path) {
  return bfpilot_smb_path(path) || bfpilot_io_network_path(path) ||
         !strncmp(path, BFPILOT_NTFS_IMAGE_ROOT "/", sizeof(BFPILOT_NTFS_IMAGE_ROOT));
}

static int text_path_safe(const char *path, int member) {
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if(bfpilot_ntfs_path(path)) return bfpilot_ntfs_root_length(path, member) != 0;
#else
  (void)member;
#endif
  return path_is_safe(path);
}

#ifdef BFPILOT_ENABLE_NTFS_IMAGE
/* Move a path onto a new image generation. */
static void ntfs_rebase(char *path, const char *generation) {
  if(generation[0])
    memcpy(path + sizeof(BFPILOT_NTFS_IMAGE_ROOT), generation, BFPILOT_NTFS_GENERATION_LENGTH);
}

struct ntfs_memory {
  const char *data;
  size_t left;
};

static ptrdiff_t ntfs_memory_fill(void *context, void *out, size_t size) {
  struct ntfs_memory *memory = context;
  size_t n = size < memory->left ? size : memory->left;
  memcpy(out, memory->data, n);
  memory->data += n;
  memory->left -= n;
  return (ptrdiff_t)n;
}

/* Read a whole NTFS text file under its path's image generation. */
static int ntfs_text_read(const char *path, char **data, size_t *size) {
  struct bfntfs_entry entry;
  int rc = bfpilot_ntfs_resolve(path, &entry);
  if(rc) { errno = -rc; return -1; }
  if(entry.kind != BFNTFS_FILE) { errno = EISDIR; return -1; }
  if(entry.size > BFPILOT_TEXT_MAX_SIZE) { errno = EFBIG; return -1; }
  char *buffer = malloc((size_t)entry.size + 1);
  if(!buffer) { errno = ENOMEM; return -1; }
  size_t used = 0;
  while(used < entry.size) {
    ssize_t n = bfpilot_ntfs_read_entry(path, entry.id, used, buffer + used, (size_t)entry.size - used);
    if(n <= 0) {
      free(buffer);
      errno = n < 0 ? (int)-n : EAGAIN;
      return -1;
    }
    used += (size_t)n;
  }
  buffer[used] = 0;
  *data = buffer;
  *size = used;
  return 0;
}

/* Replace or create an NTFS file with exactly these bytes. */
static int ntfs_text_write(const char *path, const char *data, size_t size,
                           char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1]) {
  struct ntfs_memory memory = {data, size};
  struct bfpilot_ntfs_file_source source = {size, ntfs_memory_fill, &memory, 0};
  const char *stage = "";
  int rc = bfpilot_ntfs_upload(path, &source, generation, &stage);
  bfpilot_log("ntfs text write rc=%d stage=%s size=%lu path=%s generation=%s",
              rc, stage, (unsigned long)size, path, generation);
  return rc;
}

/* Successful NTFS text reply: the file and its folder under the new generation. */
static int ntfs_text_reply(const http_request_t *req, int status, const char *path,
                           const char *generation, const char *version) {
  char moved[1024], folder[1024];
  snprintf(moved, sizeof(moved), "%s", path);
  ntfs_rebase(moved, generation);
  snprintf(folder, sizeof(folder), "%s", moved);
  char *slash = strrchr(folder, '/');
  if(slash) *slash = 0;
  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":true,\"path\":") || json_string(&b, moved) ||
     json_append(&b, ",\"currentPath\":") || json_string(&b, folder) ||
     json_append(&b, ",\"version\":") || json_string(&b, version) || json_append(&b, "}")) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, status, b.data, b.len);
}
#endif

static int open_text_snapshot(const char *path, text_snapshot_t *snapshot) {
  snapshot->writable = 1;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if(bfpilot_ntfs_path(path)) {
    if(ntfs_text_read(path, &snapshot->data, &snapshot->size)) return -1;
    snapshot->ntfs = 1;
    snapshot->writable = bfpilot_ntfs_folder_creation_enabled();
    format_text_version(snapshot->version, snapshot->data, snapshot->size);
    return 0;
  }
#endif
#ifdef BFPILOT_ENABLE_NET_READ
  if (bfpilot_io_network_path(path)) {
    bfpilot_io_t *endpoint = NULL;
    int rc = bfpilot_io_endpoint(path, &endpoint);
    if (!rc) {
      snapshot->ftp = !bfpilot_io_can_create_file(endpoint);
      if (snapshot->ftp) {
        uint64_t scope;
        rc = bfpilot_io_ftp_text_get(endpoint, path, BFPILOT_TEXT_MAX_SIZE,
                                     &snapshot->data, &snapshot->size, &scope);
        if (!rc) format_ftp_text_version(snapshot->version, snapshot->data, snapshot->size, scope);
      } else {
        rc = bfpilot_io_dav_text_get(endpoint, path, BFPILOT_TEXT_MAX_SIZE,
                                     &snapshot->data, &snapshot->size, &snapshot->dav_version);
        if (!rc) format_dav_text_version(snapshot->version, snapshot->data, snapshot->size,
                                         &snapshot->dav_version);
      }
      if (!rc) {
        snapshot->network = endpoint;
        snapshot->writable = snapshot->version[0] != 0;
        return 0;
      }
    }
    bfpilot_io_end(endpoint);
    errno = -rc;
    return -1;
  }
#endif
  if (read_edit_text(path, &snapshot->data, &snapshot->size,
                     &snapshot->mode, &snapshot->identity) != 0)
    return -1;
  if (snapshot->writable)
    format_text_version(snapshot->version, snapshot->data, snapshot->size);
  return 0;
}

static void close_text_snapshot(text_snapshot_t *snapshot) {
#ifdef BFPILOT_ENABLE_NET_READ
  bfpilot_io_end(snapshot->network);
#endif
  free(snapshot->data);
}

#ifdef BFPILOT_ENABLE_NET_READ
static int ftp_text_unconfirmed(const http_request_t *req, const char *stage) {
  const char *message = "FTP text publication or staging cleanup could not be confirmed. Reload before saving again.";
  if (!stage[0]) return serve_error(req, 502, message);
  json_buf_t body = {0};
  if (json_append(&body, "{\"ok\":false,\"error\":") || json_string(&body, message) ||
      json_append(&body, ",\"stage\":") || json_string(&body, stage) || json_append(&body, "}")) {
    free(body.data);
    return serve_error(req, 502, message);
  }
  return serve_owned(req, 502, body.data, body.len);
}
#endif

static int
text_read_request(const http_request_t *req) {
  char path[1024];
  if(!websrv_get_query_arg(req, "path", path, sizeof(path)) ||
     !text_path_safe(path, 1) || !text_extension_allowed(path)) {
    return serve_error(req, 400, "file type is not editable");
  }
  if(atomic_load(&g_job.busy) || transfer_archive_busy()) {
    return serve_error(req, 409, "another file-manager job is running");
  }

  text_snapshot_t snapshot = {0};
  if(open_text_snapshot(path, &snapshot) != 0) {
    int saved_errno = errno;
    if(saved_errno == EFBIG) return serve_error(req, 413, "text file is too large");
    if(saved_errno == ENOENT) return serve_error(req, 404, "file not found");
    if(saved_errno == EAGAIN) return serve_error(req, 409, "file changed while it was read");
    if(saved_errno == ESTALE) return serve_error(req, 409, "the folder changed; reload before opening");
    if(saved_errno == EINVAL) return serve_error(req, 400, "file type is not editable");
    return serve_error(req, 500, strerror(saved_errno));
  }
  if(!valid_utf8_text((const unsigned char *)snapshot.data, snapshot.size)) {
    close_text_snapshot(&snapshot);
    return serve_error(req, 415, "file is not valid UTF-8");
  }

  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":true,\"version\":") != 0 ||
     json_string(&b, snapshot.version) != 0 ||
     json_appendf(&b, ",\"writable\":%s,\"size\":%llu,\"text\":",
                  snapshot.writable ? "true" : "false",
                  (unsigned long long)snapshot.size) != 0 ||
     json_string(&b, snapshot.data) != 0 || json_append(&b, "}") != 0) {
    close_text_snapshot(&snapshot);
    free(b.data);
    return -1;
  }
  close_text_snapshot(&snapshot);
  return serve_owned(req, 200, b.data, b.len);
}


int
transfer_text_create_request(const http_request_t *req,
                             const char *initial_data, size_t initial_size,
                             size_t content_size) {
  char *body = NULL;
  if(read_request_body(req, initial_data, initial_size, content_size,
                       BFPILOT_ACTION_FORM_MAX_SIZE, &body) != 0) {
    int saved_errno = errno;
    return serve_error(req, saved_errno == EFBIG ? 413 : 500,
                       saved_errno == EFBIG ? "text create request is too large"
                                            : strerror(saved_errno));
  }

  char parent[1024], name[1024], path[1024];
  if(!form_get_arg(body, "path", parent, sizeof(parent)) ||
     !form_get_arg(body, "name", name, sizeof(name)) ||
     !text_path_safe(parent, 0) || !upload_segment_safe(name) ||
     !text_extension_allowed(name) ||
     join_path_checked(path, sizeof(path), parent, name) != 0) {
    free(body);
    return serve_error(req, 400, "bad text file path or unsupported extension");
  }
#ifdef BFPILOT_ENABLE_NET_READ
  char ftp_publish[8] = "";
  if (!optional_form_arg(body, "ftpPublish", ftp_publish, sizeof(ftp_publish)) ||
      (ftp_publish[0] && (strcmp(ftp_publish, "1") || !bfpilot_io_network_path(path)))) {
    free(body);
    return serve_error(req, 400, "invalid FTP text creation approval");
  }
#endif
  free(body);

  if(!job_begin("edit")) {
    return serve_error(req, 409, "another file-manager job is running");
  }
  pthread_mutex_lock(&g_job.lock);
  snprintf(g_job.source, sizeof(g_job.source), "%s", path);
  snprintf(g_job.destination, sizeof(g_job.destination), "%s", path);
  pthread_mutex_unlock(&g_job.lock);

  char version[24];
  format_text_version(version, NULL, 0);
#ifdef BFPILOT_ENABLE_NET_READ
  if(bfpilot_io_network_path(path)) {
    bfpilot_io_t *endpoint = NULL;
    int rc = bfpilot_io_endpoint(path, &endpoint);
    char stage[1024] = "";
    int ftp = !rc && !bfpilot_io_can_create_file(endpoint);
    if (!rc && job_cancelled()) rc = -ECANCELED;
    if (!rc && ftp) {
      uint64_t scope;
      rc = ftp_publish[0] ? bfpilot_io_ftp_text_put(endpoint, path, "", 0, NULL, 0,
                                                    job_cancelled, &scope, stage, sizeof(stage)) : -EPERM;
      if (!rc) format_ftp_text_version(version, "", 0, scope);
    } else if (!rc) {
      bfpilot_dav_text_version_t tag;
      rc = bfpilot_io_dav_text_put(endpoint, path, "", 0, NULL, &tag);
      if (!rc) format_dav_text_version(version, "", 0, &tag);
    }
    bfpilot_io_end(endpoint);
    if(rc) {
      errno = -rc;
      if (ftp && rc == -EINPROGRESS) {
        if (stage[0]) job_set_current(stage);
        job_end(-1, "FTP text creation could not be confirmed");
        return ftp_text_unconfirmed(req, stage);
      }
      const char *message = rc == -EEXIST ? "file already exists" :
        ftp && rc == -EPERM && !ftp_publish[0] ? "FTP text creation requires publication approval" :
        rc == -EINPROGRESS ? "creation outcome unknown; reload the folder before retrying" :
        rc == -ENOTSUP ? "this connection does not support text creation" : strerror(-rc);
      job_end(-1, message);
      return serve_error(req, rc == -EEXIST || rc == -EBUSY || rc == -ENOTSUP ? 409 :
                         rc == -ENOENT ? 404 : rc == -EACCES || rc == -EPERM ? 403 :
                         rc == -ENOSPC ? 507 : rc == -EINPROGRESS ? 502 : 500, message);
    }
    goto text_created;
  }
#endif
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if(bfpilot_ntfs_path(path)) {
    struct bfntfs_entry existing;
    char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1] = "";
    int ntfs_rc = bfpilot_ntfs_resolve(path, &existing);
    if(!ntfs_rc) ntfs_rc = -EEXIST;
    else if(ntfs_rc == -ENOENT) ntfs_rc = ntfs_text_write(path, "", 0, generation);
    if(ntfs_rc) {
      job_end(-1, "NTFS text create failed");
      return bfpilot_ntfs_write_status(req, ntfs_rc, path, generation);
    }
    bfpilot_search_mark_stale("text create");
    job_end(0, NULL);
    return ntfs_text_reply(req, 201, path, generation, version);
  }
#endif
  if(bfpilot_smb_path(path)) {
    int remote_rc = remote_text_write(path, "", 0, NULL);
    if(remote_rc) {
      int error = errno;
      job_end(-1, "text create failed");
      return serve_error(req, error == EEXIST ? 409 : error == ENOENT ? 404 :
                         error == EACCES || error == EPERM || error == EROFS ? 403 : 500,
                         error == EEXIST ? "file already exists" : strerror(error));
    }
    goto text_created;
  }

  int dir_flags = O_RDONLY | O_DIRECTORY;
#ifdef O_NOFOLLOW
  dir_flags |= O_NOFOLLOW;
#endif
  int dir_fd = open(parent, dir_flags);
  if(dir_fd < 0) {
    int saved_errno = errno;
    job_end(-1, "text create parent open failed");
    errno = saved_errno;
    if(saved_errno == ENOENT) return serve_error(req, 404, "folder not found");
    if(saved_errno == EACCES || saved_errno == EPERM || saved_errno == EROFS) {
      return serve_error(req, 403, strerror(saved_errno));
    }
    return serve_error(req, 500, strerror(saved_errno));
  }

  struct stat parent_st;
  int fd = -1;
  int rc = fstat(dir_fd, &parent_st);
  if(rc == 0 && !S_ISDIR(parent_st.st_mode)) {
    errno = ENOTDIR;
    rc = -1;
  }
  if(rc == 0) {
    pthread_mutex_lock(&g_text_lock);
    fd = bfpilot_fs_openat(dir_fd, name, O_WRONLY | O_CREAT | O_EXCL, 0777);
    if(fd < 0) {
      rc = -1;
    } else {
      apply_fchmod_0777(fd);
      if(fsync(fd) != 0) rc = -1;
      if(close(fd) != 0 && rc == 0) rc = -1;
      fd = -1;
      if(rc != 0) {
        int failure = errno;
        (void)bfpilot_fs_unlinkat(dir_fd, name, 0);
        errno = failure;
      }
    }
    pthread_mutex_unlock(&g_text_lock);
  }
  int saved_errno = errno;
  if(fd >= 0) close(fd);
  close(dir_fd);

  if(rc != 0) {
    errno = saved_errno ? saved_errno : EIO;
    job_end(-1, "text create failed");
    if(errno == EEXIST) return serve_error(req, 409, "file already exists");
    if(errno == ENOENT) return serve_error(req, 404, "folder not found");
    if(errno == EACCES || errno == EPERM || errno == EROFS) {
      return serve_error(req, 403, strerror(errno));
    }
    return serve_error(req, 500, strerror(errno));
  }

text_created:;
  bfpilot_search_mark_stale("text create");
  job_end(0, NULL);
  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":true,\"path\":") != 0 ||
     json_string(&b, path) != 0 ||
     json_append(&b, ",\"version\":") != 0 ||
     json_string(&b, version) != 0 || json_append(&b, "}") != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 201, b.data, b.len);
}


static int
delete_handler(const http_request_t *req) {
  char path[1024], recursive_text[32];
  if(!websrv_get_query_arg(req, "path", path, sizeof(path))) {
    return serve_error(req, 400, "bad path");
  }
  int recursive = websrv_get_query_arg(req, "recursive", recursive_text,
                                       sizeof(recursive_text)) &&
                  strcmp(recursive_text, "0");
  return delete_handler_values(req, path, recursive, NULL);
}


int
transfer_text_save_request(const http_request_t *req,
                           const char *initial_data, size_t initial_size,
                           size_t content_size) {
  char path[1024], expected[32];
  if(!websrv_get_query_arg(req, "path", path, sizeof(path)) ||
     !websrv_get_query_arg(req, "version", expected, sizeof(expected)) ||
     !text_path_safe(path, 1) || !text_extension_allowed(path)) {
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 400, "bad text save request");
  }
  if(!job_begin("edit")) {
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 409, "another file-manager job is running");
  }
  pthread_mutex_lock(&g_job.lock);
  snprintf(g_job.source, sizeof(g_job.source), "%s", path);
  snprintf(g_job.destination, sizeof(g_job.destination), "%s", path);
  pthread_mutex_unlock(&g_job.lock);

  char *body = NULL;
  if(read_request_body(req, initial_data, initial_size, content_size,
                       BFPILOT_TEXT_MAX_SIZE, &body) != 0) {
    int saved_errno = errno;
    job_end(-1, saved_errno == EFBIG ? "text file is too large"
                                     : "text request read failed");
    errno = saved_errno;
    return serve_error(req, saved_errno == EFBIG ? 413 : 500,
                       saved_errno == EFBIG ? "text file is too large"
                                            : strerror(saved_errno));
  }
  if(!valid_utf8_text((const unsigned char *)body, content_size)) {
    free(body);
    errno = EILSEQ;
    job_end(-1, "text file is not valid UTF-8");
    return serve_error(req, 415, "text file is not valid UTF-8");
  }

  pthread_mutex_lock(&g_text_lock);
  text_snapshot_t snapshot = {0};
  char *formatted = NULL;
  size_t formatted_size = 0;
  char version[24] = "";
#ifdef BFPILOT_ENABLE_NET_READ
  char ftp_stage[1024] = "";
#endif
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  char ntfs_generation[BFPILOT_NTFS_GENERATION_LENGTH + 1] = "";
#endif
  int rc = open_text_snapshot(path, &snapshot);
  int saved_errno = errno;
  if(rc == 0) {
    if(!snapshot.writable) {
      saved_errno = ENOTSUP;
      rc = -1;
    } else if(strcmp(expected, snapshot.version)) {
      rc = -2;
    } else if(bfpilot_text_prepare_save(
                  (const unsigned char *)body, content_size,
                  (const unsigned char *)snapshot.data, snapshot.size,
                  BFPILOT_TEXT_MAX_SIZE, &formatted, &formatted_size) != 0) {
      saved_errno = errno;
      rc = -1;
    } else if(job_cancelled()) {
      saved_errno = ECANCELED;
      rc = -1;
    } else {
#ifdef BFPILOT_ENABLE_NET_READ
      if(snapshot.ftp) {
        uint64_t scope;
        int remote_rc = bfpilot_io_ftp_text_put(snapshot.network, path, formatted,
                                                formatted_size, snapshot.data, snapshot.size,
                                                job_cancelled, &scope, ftp_stage, sizeof(ftp_stage));
        if(remote_rc) {
          saved_errno = -remote_rc;
          rc = -1;
        } else {
          format_ftp_text_version(version, formatted, formatted_size, scope);
        }
      } else if(snapshot.network) {
        bfpilot_dav_text_version_t tag;
        int remote_rc = bfpilot_io_dav_text_put(snapshot.network, path, formatted,
                                                 formatted_size, &snapshot.dav_version, &tag);
        if(remote_rc) {
          saved_errno = -remote_rc;
          rc = -1;
        } else {
          format_dav_text_version(version, formatted, formatted_size, &tag);
        }
      } else
#endif
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
      if(snapshot.ntfs) {
        int ntfs_rc = ntfs_text_write(path, formatted, formatted_size, ntfs_generation);
        saved_errno = -ntfs_rc;
        rc = ntfs_rc ? -1 : 0;
        if(!rc) format_text_version(version, formatted, formatted_size);
      } else
#endif
      {
        rc = bfpilot_smb_path(path)
            ? remote_text_write(path, formatted, formatted_size, &snapshot.identity)
            : write_edit_text_atomic(path, formatted, formatted_size, &snapshot.identity);
        saved_errno = errno;
        if(!rc) format_text_version(version, formatted, formatted_size);
      }
    }
  }
  close_text_snapshot(&snapshot);
  pthread_mutex_unlock(&g_text_lock);

  if(rc == -2) {
    free(body);
    free(formatted);
    errno = EAGAIN;
    job_end(-1, "file changed since it was opened");
    return serve_error(req, 409, "file changed since it was opened; reload before saving");
  }
  if(rc != 0) {
    free(body);
    free(formatted);
    errno = saved_errno;
#ifdef BFPILOT_ENABLE_NET_READ
    if(snapshot.ftp && saved_errno == EINPROGRESS) {
      if (ftp_stage[0]) job_set_current(ftp_stage);
      job_end(-1, "FTP text save could not be confirmed");
      return ftp_text_unconfirmed(req, ftp_stage);
    }
    if(snapshot.ftp && saved_errno == EEXIST) {
      job_end(-1, "FTP server refused text replacement");
      return serve_error(req, 409, "The FTP server declined replacement. Check permissions.");
    }
#endif
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
    if(bfpilot_ntfs_path(path) && saved_errno != EFBIG && saved_errno != ENOTSUP) {
      job_end(-1, "NTFS text save failed");
      return bfpilot_ntfs_write_status(req, -saved_errno, path, ntfs_generation);
    }
#endif
    job_end(-1, "text save failed");
    if(saved_errno == EFBIG) {
      return serve_error(req, 413,
                         "text file is too large after newline conversion");
    }
    if(saved_errno == ENOENT) return serve_error(req, 404, "file not found");
    if(saved_errno == EAGAIN) return serve_error(req, 409, "file changed during save; reload before saving");
    if(saved_errno == ENOTSUP) return serve_error(req, 409, "this connection has no strong text version for editing");
    if(saved_errno == EINPROGRESS) return serve_error(req, 502, "save outcome unknown; reload before saving again");
    if(saved_errno == EBUSY) return serve_error(req, 409, "file is locked by the server");
    if(saved_errno == EACCES || saved_errno == EPERM || saved_errno == EROFS)
      return serve_error(req, 403, strerror(saved_errno));
    if(saved_errno == ENOSPC) return serve_error(req, 507, strerror(saved_errno));
    return serve_error(req, 500, strerror(saved_errno));
  }

  free(body);
  free(formatted);
  bfpilot_search_mark_stale("text save");
  job_end(0, NULL);
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if(snapshot.ntfs) return ntfs_text_reply(req, 200, path, ntfs_generation, version);
#endif
  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":true,\"version\":") != 0 ||
     json_string(&b, version) != 0 || json_append(&b, "}") != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}


static int
write_text_atomic(const char *tmp_path, const char *final_path,
                  const char *data, size_t size, mode_t mode) {
  int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, mode);
  if(fd < 0) return -1;
  apply_fchmod_0777(fd);
  int rc = write_all_fd(fd, data, size);
  if(rc == 0 && fsync(fd) != 0) rc = -1;
  if(close(fd) != 0 && rc == 0) rc = -1;
  if(rc != 0) {
    unlink(tmp_path);
    return -1;
  }
  if(rename(tmp_path, final_path) != 0) {
    unlink(tmp_path);
    return -1;
  }
  return 0;
}


static unsigned
archive_normalize_threads_text(const char *threads) {
  if(!threads || !*threads) return 0;
  for(const unsigned char *p = (const unsigned char *)threads; *p; p++) {
    if(*p < '0' || *p > '9') return 0;
  }
  unsigned long value = strtoul(threads, NULL, 10);
  if(value > BFPILOT_ARCHIVE_MAX_THREADS) value = BFPILOT_ARCHIVE_MAX_THREADS;
  return (unsigned)value;
}

static int
archive_normalize_nice_text(const char *nice) {
  if(!nice || !*nice) return BFPILOT_ARCHIVE_DEFAULT_NICE;
  char *end = NULL;
  errno = 0;
  long value = strtol(nice, &end, 10);
  if(errno != 0 || end == nice || (end && *end)) {
    return BFPILOT_ARCHIVE_DEFAULT_NICE;
  }
  if(value < BFPILOT_ARCHIVE_MIN_NICE) value = BFPILOT_ARCHIVE_MIN_NICE;
  if(value > BFPILOT_ARCHIVE_MAX_NICE) value = BFPILOT_ARCHIVE_MAX_NICE;
  return (int)value;
}


static int
archive_bool_text_true(const char *value) {
  if(!value) return 0;
  return !strcmp(value, "1") ||
         !strcmp(value, "true") ||
         !strcmp(value, "yes") ||
         !strcmp(value, "on");
}

static unsigned
archive_merge_mode(const char *value) {
  if(!strcmp(value, "2")) return BFAB_PRESERVE;
  return archive_bool_text_true(value) ? BFAB_REPLACE : BFAB_NEW_DESTINATION;
}


static int
archive_write_status_prepared(const char *src, const char *dst,
                              unsigned threads, int priority_nice,
                              int cleanup_partial) {
  json_buf_t b = {0};
  const char *worker = "bfpilot-integrated-archive";
  const char *current = "starting integrated archive extractor";
  const char *requires_injection = "false";
  if(json_append(&b,
                 "{\"ok\":true,\"worker\":\"") != 0 ||
     json_append(&b, worker) != 0 ||
     json_append(&b,
                 "\",\"state\":\"prepared\",\"archiveType\":\"pending\","
                 "\"source\":") != 0 ||
     json_string(&b, src) != 0 ||
     json_append(&b, ",\"destination\":") != 0 ||
     json_string(&b, dst) != 0 ||
     json_append(&b, ",\"stage\":\"\",\"current\":") != 0 ||
     json_string(&b, current) != 0 ||
     json_append(&b,
                 ",\"error\":\"\",\"percent\":0,\"totalBytes\":0,"
                 "\"bytesWritten\":0,\"filesDone\":0,\"totalFiles\":0,"
                 "\"elapsedMs\":0,\"averageMBps\":0,\"errno\":0,"
                 "\"threads\":") != 0 ||
     json_appendf(&b, "%u", threads) != 0 ||
     json_append(&b, ",\"threadMode\":\"") != 0 ||
     json_append(&b, threads == 0 ? "auto" : "manual") != 0 ||
     json_appendf(&b, "\",\"priorityNice\":%d", priority_nice) != 0 ||
     json_append(&b, ",\"cleanupPartial\":") != 0 ||
     json_append(&b, cleanup_partial ? "true" : "false") != 0 ||
     json_append(&b, ","
                 "\"requiresInjection\":") != 0 ||
     json_append(&b, requires_injection) != 0 ||
     json_append(&b, "}") != 0) {
    free(b.data);
    return -1;
  }
  int rc = write_text_atomic(BFPILOT_ARCHIVE_STATUS_TMP,
                             BFPILOT_ARCHIVE_STATUS, b.data, b.len, 0666);
  free(b.data);
  return rc;
}


#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
/* The archive worker overwrites progress status in place under this lock. */
extern pthread_mutex_t bfpilot_archive_status_lock;
#endif

/* Read the status file into a new buffer. Returns 0 with *out NULL when
 * there is no status, or a positive errno (EINVAL for a bad file). */
static int
archive_status_load(char **out, size_t *out_len) {
  *out = NULL;
  *out_len = 0;
  int fd = open(BFPILOT_ARCHIVE_STATUS, O_RDONLY);
  if(fd < 0) return 0;
  struct stat status_st;
  if(fstat(fd, &status_st) != 0 || !S_ISREG(status_st.st_mode) ||
     status_st.st_size < 0 || status_st.st_size > 1024 * 1024) {
    close(fd);
    return EINVAL;
  }
  size_t length = (size_t)status_st.st_size;
  char *buf = malloc(length + 1);
  if(!buf) { close(fd); return ENOMEM; }
  size_t used = 0;
  int error = 0;
  while(used < length) {
    ssize_t got = read(fd, buf + used, length - used);
    if(got < 0 && errno == EINTR) continue;
    if(got <= 0) { error = got < 0 ? errno : EIO; break; }
    used += (size_t)got;
  }
  if(close(fd) != 0 && !error) error = errno;
  if(error) { free(buf); return error; }
  buf[used] = 0;
  *out = buf;
  *out_len = used;
  return 0;
}

static int
archive_status_handler(const http_request_t *req) {
  const char *idle_body =
      "{\"ok\":true,\"worker\":\"bfpilot-integrated-archive\","
      "\"state\":\"idle\",\"requiresInjection\":false}";
  char *buf;
  size_t n;
  /* Hold the lock only for the file read, never while sending. */
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
  pthread_mutex_lock(&bfpilot_archive_status_lock);
#endif
  int error = archive_status_load(&buf, &n);
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
  pthread_mutex_unlock(&bfpilot_archive_status_lock);
#endif
  if(error == EINVAL) return serve_error(req, 500, "invalid archive status file");
  if(error == ENOMEM) return serve_error(req, 500, "out of memory");
  if(error) return serve_error(req, 500, strerror(error));
  if(!buf || n == 0) {
    free(buf);
    return websrv_send(req->fd, 200, "application/json",
                       idle_body, strlen(idle_body));
  }
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
  if(!strstr(buf, "\"ok\":") || !strstr(buf, "\"state\":")) {
    free(buf);
    return websrv_send(req->fd, 200, "application/json",
                       idle_body, strlen(idle_body));
  }
  /* Only the producer releases archive ownership, after it has stopped. */
#endif
  return serve_owned(req, 200, buf, n);
}


static int
archive_support_handler(const http_request_t *req) {
  char body[4096];
  int length = snprintf(body, sizeof(body),
      "{\"ok\":true,\"worker\":\"bfpilot-integrated-archive\","
      "\"requiresInjection\":false,"
      "\"jobPath\":\"" BFPILOT_ARCHIVE_JOB "\","
      "\"statusPath\":\"" BFPILOT_ARCHIVE_STATUS "\","
      "\"supported\":[\"rar\",\"7z\",\"7z.001\",\"zip\",\"zipx\",\"tar\",\"gz\",\"bz2\",\"xz\",\"zst\",\"z\",\"lzma\",\"pmd\",\"arj\",\"cpio\",\"lzh\",\"cab\",\"xar\",\"xip\",\"001\"],"
      "\"passwords\":{\"rar\":true,\"7z\":true,"
      "\"zip\":\"ZipCrypto and AES\"},"
      "\"multipart\":{\"rar\":true,\"7z.001\":true,"
      "\"zip\":true},"
      "\"threading\":{\"default\":\"auto\",\"autoStrategy\":\"decoder-default\","
      "\"manualStrategy\":\"integrated\",\"autoMax\":0,\"integratedAutoMax\":%u,"
      "\"manualMax\":%u,\"statusField\":\"effectiveThreads\","
      "\"formats\":{\"rar\":{\"autoMax\":0,\"integratedAutoMax\":%u,\"manualMax\":%u},"
      "\"7z\":{\"autoMax\":0,\"integratedAutoMax\":%u,\"manualMax\":%u},"
      "\"zip\":{\"autoMax\":1,\"manualMax\":1}}},"
      "\"scheduling\":{\"defaultNice\":4,\"minNice\":-20,"
      "\"maxNice\":20,\"bestEffort\":true},"
      "\"options\":{\"cleanupPartial\":true},"
      "\"telemetry\":[\"inputWaitMBps\",\"outputWaitMBps\","
      "\"cpuUtilPercent\",\"rarMtThreadedBlocks\","
      "\"rarMtLargeBlocks\"],"
      "\"allowedRoots\":[\"/data\",\"/mnt/usb0-7\",\"/mnt/ext0-7\"]}",
      BFPILOT_ARCHIVE_AUTO_MAX_THREADS, BFPILOT_ARCHIVE_MAX_THREADS,
      BFPILOT_ARCHIVE_AUTO_MAX_THREADS, BFPILOT_ARCHIVE_RAR_MAX_THREADS,
      BFPILOT_ARCHIVE_AUTO_MAX_THREADS, BFPILOT_ARCHIVE_MAX_THREADS);
  if(length < 0 || (size_t)length >= sizeof(body)) return -1;
  return websrv_send(req->fd, 200, "application/json",
                     body, (size_t)length);
}


int
transfer_archive_prepare_request(const http_request_t *req,
                                 const char *initial_data,
                                 size_t initial_size,
                                 size_t content_size) {
  char *body = NULL;
  char src[1024] = {0};
  char dst[1024] = {0};
  char password[512] = {0};
  char threads[32] = {0};
  char nice[32] = {0};
  char cleanup_partial[16] = {0};
  char merge[16] = {0};

  if(atomic_load(&g_job.busy)
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
     || bfpilot_archive_batch_busy()
#endif
     ) {
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 409, "another file-manager job is running");
  }

#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
  int expected = 0;
  if(!atomic_compare_exchange_strong(&g_archive_busy, &expected, 1)) {
    bfpilot_log("archive prepare conflict: extraction still owns the transfer slot");
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 409, "archive extraction is already running");
  }
  /* Close the race with job_begin claiming the regular transfer flag. */
  if(atomic_load(&g_job.busy)) {
    atomic_store(&g_archive_busy, 0);
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 409, "another file-manager job is running");
  }
  __atomic_store_n(&g_archive_cancel, 0, __ATOMIC_RELAXED);
#endif

  if(read_request_body(req, initial_data, initial_size, content_size,
                       BFPILOT_ACTION_FORM_MAX_SIZE, &body) != 0) {
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
    atomic_store(&g_archive_busy, 0);
#endif
    return serve_error(req, 400, "archive prepare body is too large or invalid");
  }

  int have_src = form_get_arg(body, "src", src, sizeof(src));
  int have_dst = form_get_arg(body, "dst", dst, sizeof(dst));
  int ok = have_src && have_dst;
  if(!form_get_arg(body, "password", password, sizeof(password))) {
    password[0] = 0;
  }
  if(!form_get_arg(body, "threads", threads, sizeof(threads))) {
    snprintf(threads, sizeof(threads), "%s", "0");
  }
  if(!form_get_arg(body, "nice", nice, sizeof(nice))) {
    snprintf(nice, sizeof(nice), "%d", BFPILOT_ARCHIVE_DEFAULT_NICE);
  }
  if(!form_get_arg(body, "cleanupPartial", cleanup_partial,
                   sizeof(cleanup_partial))) {
    snprintf(cleanup_partial, sizeof(cleanup_partial), "%s", "0");
  }
  (void)form_get_arg(body,"merge",merge,sizeof(merge));
  free(body);

  if(archive_remote_path(src) || archive_remote_path(dst)) {
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
    atomic_store(&g_archive_busy, 0);
#endif
    return serve_error(req,400,archive_remote_path(src)
        ? "copy the archive to local storage before extracting"
        : "extract to local storage, then copy the completed folder");
  }

  int src_allowed = archive_path_allowed(src);
  int dst_allowed = archive_path_allowed(dst);
  int src_text_ok = config_value_safe(src, 0);
  int dst_text_ok = config_value_safe(dst, 0);
  int password_text_ok = config_value_safe(password, 1);
  int threads_text_ok = config_value_safe(threads, 1);
  int nice_text_ok = config_value_safe(nice, 1);
  int cleanup_text_ok = config_value_safe(cleanup_partial, 1);
  if(!ok || !src_allowed || !dst_allowed || !src_text_ok || !dst_text_ok ||
     !password_text_ok || !threads_text_ok || !nice_text_ok ||
     !cleanup_text_ok) {
    char err[256];
    if(ok && (!src_allowed || !dst_allowed)) snprintf(err, sizeof(err), "%s", archive_outside);
    else snprintf(err, sizeof(err),
             "bad archive request fields ok=%d src_allowed=%d "
             "dst_allowed=%d src_text=%d dst_text=%d password_text=%d "
             "threads_text=%d nice_text=%d cleanup_text=%d",
             ok, src_allowed, dst_allowed, src_text_ok, dst_text_ok,
             password_text_ok, threads_text_ok, nice_text_ok,
             cleanup_text_ok);
    int rc = serve_error(req, 400, err);
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
    atomic_store(&g_archive_busy, 0);
#endif
    return rc;
  }

  struct stat st;
  if(stat(src, &st) != 0 || !S_ISREG(st.st_mode)) {
    int rc = serve_error(req, 404, "archive source is not a file");
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
    atomic_store(&g_archive_busy, 0);
#endif
    return rc;
  }
  int destination_exists = lstat(dst, &st) == 0;
  unsigned merge_enabled = archive_merge_mode(merge);
  if(destination_exists && !(merge_enabled && S_ISDIR(st.st_mode))) {
    int rc = serve_error(req, 409, "archive destination already exists");
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
    atomic_store(&g_archive_busy, 0);
#endif
    return rc;
  }
  if(!destination_exists && errno != ENOENT) {
    int rc = serve_error(req, 500, strerror(errno));
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
    atomic_store(&g_archive_busy, 0);
#endif
    return rc;
  }

  if(mkdirs(BFPILOT_ARCHIVE_DIR) != 0) {
    int rc = serve_error(req, 500, strerror(errno));
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
    atomic_store(&g_archive_busy, 0);
#endif
    return rc;
  }

  unsigned normalized_threads = archive_normalize_threads_text(threads);
  int normalized_nice = archive_normalize_nice_text(nice);
  int cleanup_partial_enabled = archive_bool_text_true(cleanup_partial);

  /* Identical paths/options can represent a new request immediately after a
     completed extraction. Keep the daemon's durable-job deduplication unique. */
  static atomic_ullong archive_request_sequence;
  struct timespec request_time = {0};
  (void)clock_gettime(CLOCK_MONOTONIC, &request_time);
  unsigned long long request_sequence = atomic_fetch_add(&archive_request_sequence, 1);
  json_buf_t job = {0};
  if(json_append(&job, "source=") != 0 ||
     json_append(&job, src) != 0 ||
     json_append(&job, "\ndestination=") != 0 ||
     json_append(&job, dst) != 0 ||
     json_append(&job, "\npassword=") != 0 ||
     json_append(&job, password) != 0 ||
     json_append(&job, "\nthreads=") != 0 ||
     json_appendf(&job, "%u", normalized_threads) != 0 ||
     json_append(&job, "\nnice=") != 0 ||
     json_appendf(&job, "%d", normalized_nice) != 0 ||
     json_append(&job, "\ncleanupPartial=") != 0 ||
     json_append(&job, cleanup_partial_enabled ? "1" : "0") != 0 ||
     json_appendf(&job, "\nmerge=%u", merge_enabled) != 0 ||
     json_appendf(&job, "\nrequestId=%ld-%lld-%ld-%llu\n", (long)getpid(),
                  (long long)request_time.tv_sec, request_time.tv_nsec,
                  request_sequence) != 0) {
    free(job.data);
    int rc = serve_error(req, 500, "out of memory");
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
    atomic_store(&g_archive_busy, 0);
#endif
    return rc;
  }
  if(write_text_atomic(BFPILOT_ARCHIVE_JOB_TMP, BFPILOT_ARCHIVE_JOB,
                       job.data, job.len, 0600) != 0) {
    free(job.data);
    int rc = serve_error(req, 500, strerror(errno));
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
    atomic_store(&g_archive_busy, 0);
#endif
    return rc;
  }
  free(job.data);

  if(archive_write_status_prepared(src, dst, normalized_threads,
                                   normalized_nice,
                                   cleanup_partial_enabled) != 0) {
    int rc = serve_error(req, 500, strerror(errno));
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
    atomic_store(&g_archive_busy, 0);
#endif
    return rc;
  }

  bfpilot_log("archive prepare source=%s destination=%s password=%s threads=%u mode=%s nice=%d",
              src, dst, password[0] ? "provided" : "empty",
              normalized_threads, normalized_threads == 0 ? "auto" : "manual",
              normalized_nice);
  bfpilot_search_mark_stale("archive");

#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
  bfpilot_archive_notify_prepared();
  bfpilot_log("archive integrated worker job queued");
#endif

  json_buf_t res = {0};
  if(json_append(&res,
                 "{\"ok\":true,\"worker\":\"bfpilot-integrated-archive\","
                 "\"requiresInjection\":false,\"jobPath\":") != 0 ||
     json_string(&res, BFPILOT_ARCHIVE_JOB) != 0 ||
     json_append(&res, ",\"statusPath\":") != 0 ||
     json_string(&res, BFPILOT_ARCHIVE_STATUS) != 0 ||
     json_append(&res, ",\"source\":") != 0 ||
     json_string(&res, src) != 0 ||
     json_append(&res, ",\"destination\":") != 0 ||
     json_string(&res, dst) != 0 ||
     json_appendf(&res, ",\"threads\":%u,\"threadMode\":\"%s\"",
                  normalized_threads,
                  normalized_threads == 0 ? "auto" : "manual") != 0 ||
     json_appendf(&res, ",\"priorityNice\":%d", normalized_nice) != 0 ||
     json_append(&res, ",\"cleanupPartial\":") != 0 ||
     json_append(&res, cleanup_partial_enabled ? "true" : "false") != 0 ||
     json_append(&res, ",\"next\":") != 0 ||
     json_string(&res, "archive extraction started") != 0 ||
     json_append(&res, "}") != 0) {
    free(res.data);
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
    atomic_store(&g_archive_busy, 0);
#endif
    return -1;
  }
  return serve_owned(req, 200, res.data, res.len);
}


int
transfer_archive_batch_request(const http_request_t *req, const char *initial,
                                size_t initial_size, size_t content_size) {
#if !BFPILOT_ENABLE_INTEGRATED_ARCHIVE
  (void)initial;
  drain_body(req->fd, initial_size, content_size);
  return serve_error(req, 400, "integrated archive support is disabled");
#else
  int expected = 0;
  if(bfpilot_archive_batch_busy() || atomic_load(&g_job.busy) ||
     !atomic_compare_exchange_strong(&g_archive_busy, &expected, 1)) {
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 409, "another file-manager job is running");
  }
  if(atomic_load(&g_job.busy) || bfpilot_archive_batch_busy()) {
    atomic_store(&g_archive_busy, 0);
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 409, "another file-manager job is running");
  }
  /* Each raw FS byte can use a four-byte UTF8 private byte token, then percent
     encoding expands that token threefold. Two max-length paths per item. */
  const size_t form_limit = BFAB_MAX_ITEMS * (24U * BFAB_PATH_SIZE + 32U) + 4096U;
  char *body = NULL;
  int rc = read_request_body(req, initial, initial_size, content_size, form_limit, &body);
  int http = 400;
  const char *error = "invalid archive batch fields";
  bfab_job_t batch = {0};
  bfab_item_t *items = NULL;
  char expected_batch[BFAB_ID_SIZE] = {0};
  if(rc || memchr(body, 0, content_size)) goto fail;
  items = calloc(BFAB_MAX_ITEMS, sizeof(*items));
  if(!items) { error = "out of memory"; http = 500; goto fail; }
  batch.items = items; batch.state = BFAB_PREPARED; batch.revision = 1;
  batch.nice = BFPILOT_ARCHIVE_DEFAULT_NICE;
  unsigned options = 0;
  int need_destination = 0;
  for(const char *p = body; *p;) {
    const char *amp = strchr(p, '&');
    size_t length = amp ? (size_t)(amp - p) : strlen(p);
    const char *eq = memchr(p, '=', length);
    size_t key_size = eq ? (size_t)(eq - p) : length;
    char key[32], value[4097];
    if(!eq || form_component_decode(p, key_size, key, sizeof(key)) ||
       form_component_decode(eq + 1, length - key_size - 1, value, sizeof(value))) goto fail;
    if(!strcmp(key, "src") || !strcmp(key, "dst")) {
      int source = !strcmp(key, "src");
      if(batch.count >= BFAB_MAX_ITEMS || (source ? need_destination : !need_destination)) goto fail;
      (void)bfpilot_path_decode_byte_tokens(value);
      if(strlen(value) >= BFAB_PATH_SIZE || !archive_path_allowed(value) ||
         !config_value_safe(value, 0)) {
        error = !archive_remote_path(value) ? archive_outside :
                source ? "copy archives to local storage before extracting" :
                         "extract to local storage, then copy the completed folder";
        goto fail;
      }
      strcpy(source ? items[batch.count].source : items[batch.count].destination, value);
      need_destination = source;
      if(!source) batch.count++;
    } else {
      unsigned bit = !strcmp(key, "password") ? 1U : !strcmp(key, "threads") ? 2U :
        !strcmp(key, "nice") ? 4U : !strcmp(key, "cleanupPartial") ? 8U :
        !strcmp(key, "merge") ? 16U : !strcmp(key, "retryBatch") ? 32U : 0U;
      if(!bit || (options & bit) || !config_value_safe(value, 1)) goto fail;
      options |= bit;
      if(bit == 1) {
        if(strlen(value) >= sizeof(batch.password)) goto fail;
        strcpy(batch.password, value);
      } else if(bit == 2) batch.threads = archive_normalize_threads_text(value);
      else if(bit == 4) batch.nice = archive_normalize_nice_text(value);
      else if(bit == 8 && archive_bool_text_true(value)) batch.flags |= BFAB_CLEANUP;
      else if(bit == 16) {
        unsigned mode = archive_merge_mode(value);
        if(mode == BFAB_REPLACE) batch.flags |= BFAB_MERGE;
        if(mode == BFAB_PRESERVE) batch.flags |= BFAB_MERGE_PRESERVE;
      } else if(bit == 32) {
        if(!*value || strlen(value) >= sizeof(expected_batch)) goto fail;
        strcpy(expected_batch, value);
      }
    }
    if(!amp) break;
    p = amp + 1;
  }
  if(need_destination || !batch.count) goto fail;
  struct timespec stamp;
  static atomic_ullong batch_sequence;
  if(clock_gettime(CLOCK_REALTIME, &stamp)) { http = 500; error = strerror(errno); goto fail; }
  snprintf(batch.id, sizeof(batch.id), "b%lx-%llx-%lx-%llx", (unsigned long)getpid(),
           (unsigned long long)stamp.tv_sec, (unsigned long)stamp.tv_nsec,
           atomic_fetch_add(&batch_sequence, 1));
  batch.created = (uint64_t)stamp.tv_sec;
  if(bfab_validate(&batch)) goto fail;
  const int merge_existing = batch.flags & (BFAB_MERGE | BFAB_MERGE_PRESERVE);
  for(unsigned i = 0; i < batch.count; i++) {
    struct stat st;
    if(lstat(items[i].source, &st) || !S_ISREG(st.st_mode)) {
      error = "archive source is not a regular local file"; http = 404; goto fail;
    }
    int exists=lstat(items[i].destination, &st)==0;
    if(exists && !(merge_existing && S_ISDIR(st.st_mode))) {
      error = "archive destination already exists"; http = 409; goto fail;
    }
    if(!exists && errno != ENOENT) { error = strerror(errno); http = 500; goto fail; }
    for(unsigned k = 0; k < i; k++) if(!merge_existing && !strcmp(items[k].destination, items[i].destination)) {
      error = "archive batch contains duplicate destinations"; http = 409; goto fail;
    }
  }
  rc = expected_batch[0] ? bfpilot_archive_batch_retry(&batch, expected_batch) :
                           bfpilot_archive_batch_start(&batch);
  if(rc) {
    error = rc == -ESTALE ? "Archive results changed. Refresh them before retrying." : strerror(-rc);
    http = rc == -EBUSY || rc == -EAGAIN || rc == -ESTALE ? 409 : rc == -EINVAL ? 400 : 500;
    goto fail;
  }
  free(items); free(body);
  bfpilot_search_mark_stale("archive batch");
  char response[256];
  int n = snprintf(response, sizeof(response), "{\"ok\":true,\"id\":\"%s\",\"count\":%u}", batch.id, batch.count);
  // Acceptance is already durable; a disconnected browser cannot release it.
  return websrv_send(req->fd, 200, "application/json", response, (size_t)n);
fail:
  free(items); free(body);
  atomic_store(&g_archive_busy, 0);
  return serve_error(req, http, error);
#endif
}

static int
cancel_handler(const http_request_t *req) {
  char expected[32], current[32];
  if(websrv_get_query_arg(req, "jobId", expected, sizeof(expected))) {
    pthread_mutex_lock(&g_job.lock);
    snprintf(current, sizeof(current), "%lu", atomic_load(&job_sequence));
    int match = !strcmp(expected, current);
    if(match && atomic_load(&g_job.busy)) atomic_store(&g_job.cancel, 1);
    pthread_mutex_unlock(&g_job.lock);
    if(!match) return serve_error(req, 409, "Selection changed. Refresh and try again.");
    return status_handler(req);
  }
  char id[sizeof(chmod_id)] = "";
  if(websrv_get_query_arg(req, "chmodId", id, sizeof(id))) {
    pthread_mutex_lock(&g_job.lock);
    if(id[0] && !strcmp(id, chmod_id)) atomic_store(&g_job.cancel, 1);
    pthread_mutex_unlock(&g_job.lock);
    return status_handler(req);
  }
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
  int batch_rc = bfpilot_archive_batch_cancel();
  if(batch_rc) return serve_error(req, 500, "archive batch cancellation could not be journaled; current extraction asked to stop");
#endif
  __atomic_store_n(&g_archive_cancel, 1, __ATOMIC_RELAXED);
  if(download_cancel_pending()) return status_handler(req);
  if(atomic_load(&g_job.busy)) {
    atomic_store(&g_job.cancel, 1);
  }
  return status_handler(req);
}


int
transfer_request(const http_request_t *req, const char *url) {
  if(!strcmp(url,"/api/fs/smb/connections"))return smb_records_request(req);
#ifdef BFPILOT_ENABLE_NET_READ
  if(!strcmp(url, "/api/fs/net/connections")) return net_records_request(req);
#endif
  if(!strcmp(url, "/api/fs/list")) return list_request(req);
  if(!strncmp(url, "/api/fs/search", 14) &&
     (url[14] == 0 || url[14] == '/')) {
    return bfpilot_search_request(req, url);
  }
  if(!strcmp(url, "/api/fs/stat")) return stat_request(req);
  if(!strcmp(url, "/api/fs/du")) return du_request(req);
  if(!strcmp(url, "/api/fs/places")) return places_request(req);
  if(!strcmp(url, "/api/fs/usb")) return places_request(req);
  if(!strcmp(url, "/api/fs/shortcut/add")) return update_shortcut_request(req, SHORTCUT_ADD);
  if(!strcmp(url, "/api/fs/shortcut/delete")) return update_shortcut_request(req, SHORTCUT_REMOVE);
  if(!strcmp(url, "/api/fs/shortcut/rename")) return update_shortcut_request(req, SHORTCUT_RENAME);
  if(!strcmp(url, "/api/fs/copy")) return spawn_copy_or_move(req, 0);
  if(!strcmp(url, "/api/fs/move")) return spawn_copy_or_move(req, 1);
  if(!strcmp(url, "/api/fs/delete")) return delete_handler(req);
  if(!strcmp(url, "/api/fs/mkdir")) return mkdir_handler(req);
  if(!strcmp(url, "/api/fs/rename")) return rename_handler(req);
  if(!strcmp(url, "/api/fs/job/status")) return status_handler(req);
  if(!strcmp(url, "/api/fs/upload/status")) return upload_status_request(req);
  if(!strcmp(url, "/api/fs/transfer/stats")) return transfer_stats_handler(req);
  if(!strcmp(url, "/api/fs/download")) return download_stream_request(req);
  if(!strcmp(url, "/api/fs/pkg/status")) return bfpilot_pkg_status_request(req);
  if(!strcmp(url, "/api/fs/pkg/results")) return bfpilot_pkg_results_request(req);
  if(!strcmp(url, "/api/fs/text")) return text_read_request(req);
  if(!strcmp(url, "/api/fs/archive/status")) return archive_status_handler(req);
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
  if(!strcmp(url, "/api/fs/archive/batch/status")) {
    char *body = NULL; size_t size = 0;
    char summary[8]={0};websrv_get_query_arg(req,"summary",summary,sizeof(summary));
    int rc = !strcmp(summary,"1") ? bfpilot_archive_batch_summary(&body,&size) :
                                   bfpilot_archive_batch_status(&body, &size);
    return rc ? serve_error(req, 500, strerror(-rc)) : serve_owned(req, 200, body, size);
  }
#endif
  if(!strcmp(url, "/api/fs/archive/support")) return archive_support_handler(req);
  if(!strcmp(url, "/api/fs/job/cancel")) return cancel_handler(req);
  if(!strcmp(url, "/api/fs/launch") ||
     !strcmp(url, "/api/fs/launch-elf") ||
     !strcmp(url, "/api/launch-elf")) return bfpilot_launch_request(req);
  if(!strcmp(url, "/api/fs/chmod")) return chmod_request(req);
  if(!strcmp(url, "/api/fs/pkg/info")) return pkg_info_request(req);
  if(!strcmp(url, "/api/fs/pkg/icon")) return pkg_icon_request(req);
  return serve_error(req, 404, "no such endpoint");
}


static int
upload_segment_safe(const char *seg) {
  if(!seg || !*seg) return 0;
  if(!strcmp(seg, ".") || !strcmp(seg, "..")) return 0;
  for(const unsigned char *p = (const unsigned char *)seg; *p; p++) {
    if(*p == '/' || *p == '\\' || *p < 0x20 || *p == 0x7f) return 0;
  }
  return 1;
}


static int
write_all_fd(int fd, const void *data, size_t size) {
  const char *p = data;
  while(size > 0) {
    ssize_t n = write(fd, p, size);
    if(n < 0) {
      if(errno == EINTR) continue;
      return -1;
    }
    if(n == 0) {
      errno = ENOSPC;
      return -1;
    }
    p += n;
    size -= (size_t)n;
  }
  return 0;
}

static int
check_free_space_for_bytes(const char *path, unsigned long long required,
                           unsigned long long *available_out) {
  struct statvfs vfs;
  if(available_out) *available_out = 0;
  if(required == 0) return 0;
  if(statvfs(path, &vfs) != 0) return -1;

  unsigned long long block =
      vfs.f_frsize ? (unsigned long long)vfs.f_frsize
                   : (unsigned long long)vfs.f_bsize;
  unsigned long long available =
      block != 0 && vfs.f_bavail > ULLONG_MAX / block
          ? ULLONG_MAX
          : (unsigned long long)vfs.f_bavail * block;
  /* Staging needs room for the full incoming file. Actual writes and sync
   * still check for allocation overhead and changes since this snapshot. */
  if(available_out) *available_out = available;
  return available >= required ? 0 : 1;
}


/* Reads the rest of a refused body so the connection can be used again. A long
 * one is not worth the wait: the connection ends instead. */
#define DRAIN_LIMIT (1024 * 1024)
static void
drain_body(int fd, size_t already_read, size_t content_size) {
  char buf[8192];
  size_t remaining = content_size > already_read ? content_size - already_read : 0;
  if(remaining > DRAIN_LIMIT) {
    websrv_conn_set_keep_alive(0);
    return;
  }
  while(remaining > 0) {
    size_t want = remaining < sizeof(buf) ? remaining : sizeof(buf);
    ssize_t n = recv(fd, buf, want, 0);
    if(n < 0) {
      if(errno == EINTR) continue;
      break;
    }
    if(n == 0) break;
    remaining -= (size_t)n;
  }
  if(remaining) websrv_conn_set_keep_alive(0);
}


static int
sync_writeback_checkpoint(int fd, unsigned long long *bytes_since_sync,
                          long *sync_ms, unsigned int *sync_count) {
  if(!bytes_since_sync || *bytes_since_sync < BFPILOT_WRITEBACK_SYNC_BYTES) {
    return 0;
  }
  long started = monotonic_ms();
  if(fsync(fd) != 0) return -1;
  long ended = monotonic_ms();
  if(sync_ms && ended > started) *sync_ms += ended - started;
  if(sync_count) (*sync_count)++;
  *bytes_since_sync = 0;
  atomic_fetch_add(&g_job.writeback_syncs, 1);
  return 0;
}


/* How long an upload may receive nothing before it fails. Wi-Fi links to
 * the console can pause for well over 8 s; TCP's own retry back-off after
 * a loss alone can exceed that. */
#define UPLOAD_IDLE_TIMEOUT_S 30

#include "remote_upload.inc"

static void local_upload_fail(const char *id, const char *stage, int failure_errno,
                              char *error, size_t error_size) {
  const char *retained = "";
  if(*stage && unlink(stage) != 0 && errno != ENOENT) {
    int cleanup_error = errno;
    retained = stage;
    size_t used = strlen(error);
    snprintf(error + used, error_size - used,
             ". Temporary file cleanup failed: %s. See %s for its path.",
             strerror(cleanup_error), *id ? "Results" : "Logs");
    bfpilot_log("upload cleanup failed id=%s errno=%d stage=%s",
                *id ? id : "-", cleanup_error, stage);
  }
  upload_receipt_update(id, UPLOAD_FAILED, error, retained);
  errno = failure_errno;
  job_end(-1, error);
}

#ifdef BFPILOT_ENABLE_NTFS_IMAGE
struct ntfs_upload_body {
  const http_request_t *req;
  const char *initial;
  size_t initial_left, remaining, received;
  long waited_ms;
  int receive_errno;
};

/* The image stays exclusively locked while the body arrives, so a client
 * that trickles data must not hold it indefinitely. Only time spent
 * waiting in recv counts: the image writes between receives are the
 * console's own storage time. After a grace period of waiting, the
 * client's rate must stay above this floor; the per-receive timeout
 * covers a client that stops sending. Users can also cancel the job.
 * Console Wi-Fi was measured at 84-314 KiB/s, so the floor only catches
 * deliberate trickling, not a weak link. */
#define NTFS_UPLOAD_GRACE_MS 20000L
#define NTFS_UPLOAD_MIN_BYTES_PER_SEC (16L * 1024L)

static int ntfs_upload_too_slow(const struct ntfs_upload_body *body) {
  long elapsed = body->waited_ms;
  if(elapsed <= NTFS_UPLOAD_GRACE_MS) return 0;
  return (double)body->received * 1000.0 <
         (double)(elapsed - NTFS_UPLOAD_GRACE_MS) * (double)NTFS_UPLOAD_MIN_BYTES_PER_SEC;
}

/* Count received body bytes toward the request and the job's progress. */
static void ntfs_upload_count(struct ntfs_upload_body *body, size_t n) {
  body->remaining -= n;
  body->received += n;
  atomic_fetch_add(&g_job.read_bytes, (long)n);
  atomic_fetch_add(&g_job.written_bytes, (long)n);
  atomic_fetch_add(&g_job.copied_bytes, (long)n);
}

/* Feed the request body to the NTFS writer. Each writer call grows the file
 * through the journal, so the buffer is filled completely (or to the end of
 * the body) rather than handing over one network packet at a time; on the
 * console that per-packet cost held uploads near 11 KiB/s. A short or
 * failed receive ends the write so the staged file is discarded. */
static ptrdiff_t ntfs_upload_fill(void *context, void *data, size_t size) {
  struct ntfs_upload_body *body = context;
  if(size > body->remaining) size = body->remaining;
  if(!size) return 0;
  size_t filled = 0;
  if(body->initial_left) {
    filled = size < body->initial_left ? size : body->initial_left;
    memcpy(data, body->initial, filled);
    body->initial += filled;
    body->initial_left -= filled;
    ntfs_upload_count(body, filled);
  }
  while(filled < size) {
    if(job_cancelled()) return -1;
    if(ntfs_upload_too_slow(body)) {
      body->receive_errno = ETIMEDOUT;
      return -2;
    }
    ssize_t n;
    long wait_started = monotonic_ms();
    do n = recv(body->req->fd, (char *)data + filled, size - filled, 0); while(n < 0 && errno == EINTR);
    body->waited_ms += monotonic_ms() - wait_started;
    if(n < 0) {
      body->receive_errno = errno == EAGAIN || errno == EWOULDBLOCK ? ETIMEDOUT : errno;
      return -2;
    }
    if(n == 0) {
      body->receive_errno = ECONNRESET;
      break; /* hand over what arrived; the next call reports the early end */
    }
    filled += (size_t)n;
    ntfs_upload_count(body, (size_t)n);
  }
  return (ptrdiff_t)filled;
}

/* Create the missing folders of a folder upload below dest. dir receives
 * the deepest folder under the newest generation. */
static int ntfs_upload_folders(const char *dest, const char *relpath, char *dir, size_t size) {
  int written = snprintf(dir, size, "%s", dest);
  if(written < 0 || (size_t)written >= size) return -ENAMETOOLONG;
  size_t length = strlen(dir);
  while(length > 1 && dir[length - 1] == '/') dir[--length] = 0;
  char segments[768];
  snprintf(segments, sizeof(segments), "%s", relpath);
  char *cursor = NULL;
  for(char *seg = strtok_r(segments, "/", &cursor); seg; seg = strtok_r(NULL, "/", &cursor)) {
    if(!upload_segment_safe(seg)) return -EINVAL;
    size_t used = strlen(dir);
    if(used + strlen(seg) + 2 >= size) return -ENAMETOOLONG;
    snprintf(dir + used, size - used, "/%s", seg);
    struct bfntfs_entry entry;
    int rc = bfpilot_ntfs_resolve(dir, &entry);
    if(!rc && entry.kind != BFNTFS_DIRECTORY) return -ENOTDIR;
    if(rc == -ENOENT) {
      char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1];
      struct bfpilot_ntfs_mkdir_detail detail;
      rc = bfpilot_ntfs_mkdir(dir, generation, &detail);
      ntfs_rebase(dir, generation);
      if(rc == -EEXIST) rc = 0;
    }
    if(rc) return rc;
  }
  return 0;
}

static int
ntfs_upload_request(const http_request_t *req, const char *upload_id, const char *final_path,
                    const char *initial_data, size_t initial_size, size_t content_size) {
  if(!job_begin("upload")) {
    upload_receipt_finish(upload_id, UPLOAD_FAILED, "another file-manager job is running");
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 409, "another file-manager job is running");
  }
  atomic_store(&g_job.total_files, 1);
  atomic_store(&g_job.total_bytes, (long)content_size);
  job_set_current(final_path);
  struct timeval tv = {UPLOAD_IDLE_TIMEOUT_S, 0};
  (void)setsockopt(req->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  struct ntfs_upload_body body = {req, initial_data,
                                  initial_size < content_size ? initial_size : content_size,
                                  content_size, 0, 0, 0};
  char replace[8];
  struct bfpilot_ntfs_file_source source = {content_size, ntfs_upload_fill, &body,
      !websrv_get_query_arg(req, "overwrite", replace, sizeof(replace)) || strcmp(replace, "1")};
  char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1];
  const char *stage = "";
  long started_ms = monotonic_ms();
  int rc = bfpilot_ntfs_upload(final_path, &source, generation, &stage);
  long elapsed_ms = monotonic_ms() - started_ms;
  if(rc == -EINVAL && body.receive_errno) rc = -body.receive_errno;
  bfpilot_log("ntfs upload id=%s rc=%d stage=%s declared=%lu received=%lu elapsed_ms=%ld path=%s generation=%s",
              *upload_id ? upload_id : "-", rc, stage, (unsigned long)content_size,
              (unsigned long)(content_size - body.remaining), elapsed_ms, final_path, generation);
  if(rc) {
    /* Unread body bytes cannot be resynchronized on this connection. */
    if(body.remaining) websrv_conn_set_keep_alive(0);
    upload_receipt_finish(upload_id, UPLOAD_FAILED, strerror(-rc));
    job_end(-1, strerror(-rc));
    if(rc == -ETIMEDOUT)
      return serve_error(req, 408, "upload was too slow; the NTFS image was released");
    if(rc == -ECONNRESET)
      return serve_error(req, 400, "upload body ended early");
    return bfpilot_ntfs_write_status(req, rc, final_path, generation);
  }
  atomic_store(&g_job.done_files, 1);
  bfpilot_search_mark_stale("upload");
  int saved_receipt = upload_receipt_update(upload_id, UPLOAD_COMPLETE, NULL, "");
  job_end(0, NULL);
  if(saved_receipt)
    return serve_error(req, 502, "Upload was published. Its receipt could not be saved. Check the destination before retrying.");
  char published[1024];
  snprintf(published, sizeof(published), "%s", final_path);
  memcpy(published + sizeof(BFPILOT_NTFS_IMAGE_ROOT), generation, BFPILOT_NTFS_GENERATION_LENGTH);
  char *slash = strrchr(published, '/');
  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":true,\"path\":") != 0 || json_string(&b, published) != 0 ||
     json_append(&b, ",\"currentPath\":") != 0) {
    free(b.data);
    return -1;
  }
  *slash = 0;
  if(json_string(&b, published) != 0 ||
     json_appendf(&b, ",\"uploadId\":\"%s\",\"size\":%lu,\"elapsedMs\":%ld,\"keepAliveHint\":true}",
                  upload_id, (unsigned long)content_size, elapsed_ms) != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}
#endif

/* Tells the page which upload targets already exist, so it can ask first.
 * The upload itself checks again. */
int
transfer_upload_check_request(const http_request_t *req, const char *initial_data,
                              size_t initial_size, size_t content_size) {
  char *body = NULL;
  if(read_request_body(req, initial_data, initial_size, content_size,
                       BFPILOT_DOWNLOAD_FORM_MAX_SIZE, &body) != 0)
    return serve_error(req, errno == EFBIG ? 413 : 500, strerror(errno));
  json_buf_t b = {0};
  bfpilot_io_t *endpoint = NULL;
  size_t index = 0, found = 0;
  int failed = json_append(&b, "{\"ok\":true,\"existing\":[") != 0;
  const char *cursor = body;
  while(!failed && cursor && *cursor) {
    const char *end = strchr(cursor, '&');
    size_t size = end ? (size_t)(end - cursor) : strlen(cursor);
    char path[1024];
    struct stat st;
    int rc = -EINVAL, remote = 0;
    int decoded = size > 5 && !strncmp(cursor, "path=", 5) && index < BFPILOT_DOWNLOAD_MAX_PATHS &&
       !form_component_decode(cursor + 5, size - 5, path, sizeof(path));
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
    struct bfntfs_entry entry;
    if(decoded && bfpilot_ntfs_path(path)) {
      rc = bfpilot_ntfs_resolve(path, &entry);
      if(!rc) st.st_mode = entry.kind == BFNTFS_FILE ? S_IFREG : S_IFDIR;
      decoded = 0;
    }
#endif
    if(decoded && (bfpilot_path_decode_byte_tokens(path), path_is_safe(path))) {
      if(!bfpilot_io_virtual_path(path)) rc = lstat(path, &st) == 0 ? 0 : -errno;
      else {
        remote = 1;
        /* One page sends one folder, so a single connection serves them all. */
        rc = endpoint ? 0 : bfpilot_io_endpoint(path, &endpoint);
        if(!rc) rc = bfpilot_io_lstat(endpoint, path, &st);
      }
    }
    /* A name that cannot be checked is left to its own upload, which refuses
     * to replace anything. Only a lost connection affects all of them. */
    if(rc && remote &&
       rc != -ENOENT && rc != -ENOTDIR && rc != -EINVAL && rc != -ENAMETOOLONG) {
      bfpilot_io_end(endpoint);
      free(b.data);
      free(body);
      return serve_error(req, net_http_status(rc), net_error_text(rc));
    }
    if(!rc) {
      char stamp[ENTRY_STAMP] = "";
      if(decoded && !remote) entry_stamp(stamp, &st);
      failed = json_appendf(&b, "%s{\"index\":%lu,\"file\":%s,\"stamp\":\"%s\"}", found++ ? "," : "",
                            (unsigned long)index, S_ISREG(st.st_mode) ? "true" : "false", stamp) != 0;
    }
    index++;
    cursor = end ? end + 1 : NULL;
  }
  bfpilot_io_end(endpoint);
  free(body);
  if(failed || json_append(&b, "]}") != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}


/* An overwrite approval applies to the file present when this upload began.
 * A zero mode records a missing target (including a not-yet-created parent). */
static int
upload_target_check(const char *path, int overwrite, struct stat *target) {
  if(lstat(path, target) != 0) {
    if(errno != ENOENT && errno != ENOTDIR) return -errno;
    target->st_mode = 0;
    return 0;
  }
  return overwrite && S_ISREG(target->st_mode) ? 0 : -EEXIST;
}

static int
upload_target_recheck(const char *path, const struct stat *target) {
  struct stat now;
  if(lstat(path, &now) != 0) {
    if(errno != ENOENT) return -errno;
    return target->st_mode ? -EAGAIN : 0;
  }
  if(!target->st_mode) return -EEXIST;
  return remote_identity(target, &now, 1) ? 0 : -EAGAIN;
}


#include "upload_resume.inc"

int
transfer_upload_request(const http_request_t *req, const char *initial_data,
                        size_t initial_size, size_t content_size) {
  struct upload_resume resume = {0};
  char dest[1024], fname[256], relpath[768];
  char dir[1024], final_path[1024], staging_path[1152];
  char upload_id[UPLOAD_ID_LENGTH + 1] = {0};

  errno = 0;
  int has_upload_id = websrv_get_query_arg(req, "uploadId", upload_id, sizeof(upload_id));
  if((has_upload_id && !upload_id_valid(upload_id)) || (!has_upload_id && errno)) {
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 400, "invalid upload ID");
  }
  if(upload_resume_args(req, &resume) ||
     (resume.keep && (!*upload_id ||
       !websrv_get_query_arg(req, "path", dest, sizeof(dest)) || bfpilot_io_virtual_path(dest)))) {
    websrv_conn_set_keep_alive(0);
    return serve_error(req, 400, "Invalid upload continuation");
  }
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if(websrv_get_query_arg(req, "path", dest, sizeof(dest)) && bfpilot_ntfs_path(dest)) {
    errno = 0;
    int ntfs_relpath = websrv_get_query_arg(req, "relpath", relpath, sizeof(relpath));
    if(!bfpilot_ntfs_root_length(dest, 0) ||
       !websrv_get_query_arg(req, "filename", fname, sizeof(fname)) || !upload_segment_safe(fname) ||
       (!ntfs_relpath && errno)) {
      drain_body(req->fd, initial_size, content_size);
      return serve_error(req, 400, "bad upload target");
    }
    int folders = ntfs_upload_folders(dest, ntfs_relpath ? relpath : "", dir, sizeof(dir));
    if(folders || join_path_checked(final_path, sizeof(final_path), dir, fname) != 0) {
      drain_body(req->fd, initial_size, content_size);
      if(folders)
        return bfpilot_ntfs_write_status(req, folders, dir, "");
      return serve_error(req, 400, "upload path too long");
    }
    int receipt = upload_receipt_begin(upload_id, content_size, final_path);
    if(receipt != 0) {
      websrv_conn_set_keep_alive(0);
      return serve_error(req, receipt == -EEXIST ? 409 : 503,
                         receipt == -EEXIST ? "upload ID already used" : "upload receipt storage is unavailable");
    }
    return ntfs_upload_request(req, upload_id, final_path, initial_data, initial_size, content_size);
  }
#endif
  if(!websrv_get_query_arg(req, "path", dest, sizeof(dest)) ||
     !path_is_safe(dest) ||
     !websrv_get_query_arg(req, "filename", fname, sizeof(fname)) ||
     !upload_segment_safe(fname)) {
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 400, "bad upload target");
  }

  errno = 0;
  int has_relpath = websrv_get_query_arg(req, "relpath", relpath, sizeof(relpath));
  int bad_relpath = !has_relpath && errno;
  char unique[8] = "";
  errno = 0;
  int unique_ftp = websrv_get_query_arg(req, "unique", unique, sizeof(unique));
  if (bad_relpath ||
      (unique_ftp && (strcmp(unique, "1") || has_relpath || !bfpilot_io_network_path(dest))) ||
      (!unique_ftp && errno)) {
    websrv_conn_set_keep_alive(0);
    return serve_error(req, 400, "invalid server-generated FTP upload target");
  }
  char ftp_publish[8];
  errno = 0;
  int named_ftp = websrv_get_query_arg(req, "ftpPublish", ftp_publish, sizeof(ftp_publish));
  if((named_ftp && (strcmp(ftp_publish, "1") || unique_ftp || !bfpilot_io_network_path(dest))) ||
     (!named_ftp && errno)) {
    websrv_conn_set_keep_alive(0);
    return serve_error(req, 400, "invalid FTP upload approval");
  }
  char revision[17] = {0};
  errno = 0;
  int has_revision = websrv_get_query_arg(req, "revision", revision, sizeof(revision));
  if((has_revision && (unique_ftp || named_ftp || !bfpilot_io_network_path(dest) || !dav_revision_valid(revision))) ||
     (!has_revision && errno)) {
    websrv_conn_set_keep_alive(0);
    return serve_error(req, 400, "invalid WebDAV replacement revision");
  }
  char overwrite_text[4];
  int overwrite = websrv_get_query_arg(req, "overwrite", overwrite_text, sizeof(overwrite_text)) &&
                  !strcmp(overwrite_text, "1");
  snprintf(dir, sizeof(dir), "%s", dest);
  size_t dlen = strlen(dir);
  while(dlen > 1 && dir[dlen - 1] == '/') dir[--dlen] = 0;

  if(has_relpath) {
    char *next = NULL;
    for(char *part = strtok_r(relpath, "/", &next); part; part = strtok_r(NULL, "/", &next)) {
      if(!upload_segment_safe(part)) {
        drain_body(req->fd, initial_size, content_size);
        return serve_error(req, 400, "bad relative path");
      }
      size_t length = strlen(part);
      size_t separator = dir[dlen - 1] == '/' ? 0 : 1;
      if(length + separator >= sizeof(dir) - dlen) {
        drain_body(req->fd, initial_size, content_size);
        return serve_error(req, 400, "upload path too long");
      }
      if(separator) dir[dlen++] = '/';
      memcpy(dir + dlen, part, length + 1);
      dlen += length;
    }
  }

  if(join_path_checked(final_path, sizeof(final_path), dir, fname) != 0) {
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 400, "upload path too long");
  }
  if(content_size > LONG_MAX) {
    websrv_conn_set_keep_alive(0);
    return serve_error(req, 413, "upload is too large");
  }
  if(upload_resume_lookup(&resume, final_path, content_size) ||
     (resume.keep && content_size + resume.offset < UPLOAD_RESUME_MIN)) {
    websrv_conn_set_keep_alive(0);
    return serve_error(req, 409, "Saved upload unavailable. Start over.");
  }
  const size_t logical_size = content_size + resume.offset;
  int receipt = upload_receipt_begin(upload_id, logical_size, unique_ftp ? dir : final_path);
  if(receipt != 0) {
    websrv_conn_set_keep_alive(0);
    return serve_error(req, receipt == -EEXIST ? 409 : 503,
                       receipt == -EEXIST ? "upload ID already used" : "upload receipt storage is unavailable");
  }
  if(bfpilot_io_virtual_path(final_path))
    return remote_upload_request(req, upload_id, dir, final_path, initial_data,
                                  initial_size, content_size, unique_ftp, named_ftp, revision, overwrite);
  if(bfpilot_drive_missing(dir)) {
    static const char missing[] = "The drive is not connected.";
    upload_receipt_finish(upload_id, UPLOAD_FAILED, missing);
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 409, missing);
  }
  struct stat original_target;
  int target_rc = upload_target_check(final_path, overwrite, &original_target);
  char expected[ENTRY_STAMP] = "";
  if(!target_rc && websrv_get_query_arg(req, "expected", expected, sizeof(expected)) &&
     (!original_target.st_mode || !stamp_matches(expected, &original_target))) target_rc = -EAGAIN;
  if(target_rc) {
    const char *message = target_rc == -EAGAIN ? "Destination changed. Refresh and try again." :
                          target_rc == -EEXIST ? "destination already exists" : strerror(-target_rc);
    upload_receipt_finish(upload_id, UPLOAD_FAILED, message);
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, target_rc == -EEXIST || target_rc == -EAGAIN ? 409 : 500, message);
  }
  if(!job_begin("upload")) {
    upload_receipt_finish(upload_id, UPLOAD_FAILED, "another file-manager job is running");
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 409, "another file-manager job is running");
  }
  pthread_mutex_lock(&g_job.lock);
  snprintf(g_job.source, sizeof(g_job.source), "%s", fname);
  snprintf(g_job.destination, sizeof(g_job.destination), "%s", final_path);
  pthread_mutex_unlock(&g_job.lock);
  atomic_store(&g_job.total_files, 1);
  atomic_store(&g_job.total_bytes, (long)logical_size);
  job_set_current(final_path);

  if(mkdirs(dir) != 0) {
    int saved_errno = errno;
    drain_body(req->fd, initial_size, content_size);
    errno = saved_errno;
    job_end(-1, "upload target creation failed");
    upload_receipt_finish(upload_id, UPLOAD_FAILED, strerror(saved_errno));
    return serve_error(req, 500, strerror(saved_errno));
  }
  unsigned long long upload_available = 0;
  int space_rc = check_free_space_for_bytes(
      dir, (unsigned long long)content_size, &upload_available);
  if(space_rc != 0) {
    int saved_errno = space_rc < 0 ? errno : ENOSPC;
    drain_body(req->fd, initial_size, content_size);
    errno = saved_errno;
    job_end(-1, space_rc < 0 ? "upload statvfs failed"
                             : "not enough free space for upload");
    if(space_rc < 0) {
      upload_receipt_finish(upload_id, UPLOAD_FAILED, strerror(saved_errno));
      return serve_error(req, 500, strerror(saved_errno));
    }
    char msg[192];
    snprintf(msg, sizeof(msg),
             "not enough free space for upload: need %llu bytes, "
             "available %llu bytes",
             (unsigned long long)content_size, upload_available);
    upload_receipt_finish(upload_id, UPLOAD_FAILED, msg);
    return serve_error(req, 507, msg);
  }

  if(bfpilot_stage_path(dir, "upload", staging_path, sizeof(staging_path)) != 0) {
    int error = errno;
    drain_body(req->fd, initial_size, content_size);
    errno = error; job_end(-1, "upload private staging failed");
    upload_receipt_finish(upload_id, UPLOAD_FAILED, strerror(error));
    return serve_error(req, 500, strerror(error));
  }
  int out = -1;
  if(*resume.previous) {
    int opened = upload_resume_file(&resume, staging_path);
    if(opened < 0) {
      const char *message = "Saved upload could not be verified. Start over.";
      websrv_conn_set_keep_alive(0);
      upload_receipt_finish(upload_id, UPLOAD_FAILED, message);
      job_end(-1, message);
      return serve_error(req, 409, message);
    }
    if(!resume.discard) {
      out = opened;
      atomic_store(&g_job.copied_bytes, (long)resume.offset);
    }
  }
  if(out < 0) out = open(staging_path, O_WRONLY | O_CREAT | O_EXCL, 0777);
  if(out < 0) {
    int saved_errno = errno;
    drain_body(req->fd, initial_size, content_size);
    errno = saved_errno;
    job_end(-1, "upload staging open failed");
    upload_receipt_finish(upload_id, UPLOAD_FAILED, strerror(saved_errno));
    return serve_error(req, 500, strerror(saved_errno));
  }
  /* Record the exclusively created stage before receiving or writing body data.
   * After restart the receipt can name it without assuming it still exists. */
  int receipt_rc = upload_receipt_update(upload_id, UPLOAD_PENDING, NULL, staging_path);
  if(receipt_rc) {
    char error[200] = "Upload temporary path could not be recorded";
    close(out);
    websrv_conn_set_keep_alive(0);
    local_upload_fail(upload_id, staging_path, -receipt_rc, error, sizeof(error));
    return serve_error(req, 503, error);
  }
  apply_fchmod_0777(out);

  /*
   * No posix_fallocate on the upload path.
   *
   * For multi‑GB bodies, fallocate on PFS can take a long time while the
   * browser is already streaming the POST body. Kernel RCVBUF fills, the
   * TCP window closes, and measured rates collapse to 1–2 MB/s (or stall).
   * Free space is already preflighted via statvfs; free-space mid-write
   * still fails cleanly. Matches v0.3.1-test6-perf8 and zftpd STOR.
   */

  int upload_buffer_aligned = 0;
  char *buf = alloc_aligned_io_buffer(UPLOAD_BUF_SIZE,
                                      &upload_buffer_aligned);
  if(!buf) {
    char error[200] = "out of memory";
    close(out);
    local_upload_fail(upload_id, staging_path, ENOMEM, error, sizeof(error));
    drain_body(req->fd, initial_size, content_size);
    return serve_error(req, 500, error);
  }

  int failed = 0;
  int receive_failed = 0;
  int failure_errno = 0;
  char err[200] = {0};
  size_t bytes = 0;
  size_t remaining = content_size;
  struct exfat_output exfat;
  exfat_output_init(&exfat, staging_path, remaining);
  long started_ms = monotonic_ms();
  long recv_ms = 0;
  long write_ms = 0;
  long sync_ms = 0;
  unsigned int sync_count = 0;
  unsigned long long bytes_since_sync = 0;

  if(initial_size > remaining) initial_size = remaining;
  bfpilot_log("upload begin id=%s declared=%lu initial=%lu buf_size=%u path=%s",
              *upload_id ? upload_id : "-", (unsigned long)content_size,
              (unsigned long)initial_size, (unsigned int)UPLOAD_BUF_SIZE, final_path);
  if(!*upload_id) bfpilot_log("upload temporary path=%s", staging_path);
  if(initial_size > 0) {
    atomic_fetch_add(&g_job.read_bytes, (long)initial_size);
    long w0 = monotonic_ms();
    int write_rc = write_all_fd(out, initial_data, initial_size);
    if(!write_rc) write_rc = exfat_output_advance(&exfat, &out, initial_size);
    int write_error = write_rc ? errno : 0;
    write_ms += monotonic_ms() - w0;
    if(write_rc != 0) {
      failed = 1;
      failure_errno = write_error ? write_error : EIO;
      snprintf(err, sizeof(err), "write: %s", strerror(failure_errno));
    } else {
      bytes += initial_size;
      bytes_since_sync += initial_size;
      atomic_fetch_add(&g_job.written_bytes, (long)initial_size);
      atomic_fetch_add(&g_job.copied_bytes, (long)initial_size);
      if(sync_writeback_checkpoint(out, &bytes_since_sync, &sync_ms,
                                   &sync_count) != 0) {
        failed = 1;
        failure_errno = errno ? errno : EIO;
        snprintf(err, sizeof(err), "fsync: %s", strerror(failure_errno));
      }
    }
    remaining -= initial_size;
  }

  /*
   * Exact zftpd PS5 STOR / ftpsrv STOR / perf8 pattern:
   *   recv(up to the configured 2 MiB) → write those bytes → recv again.
   * Do NOT use MSG_WAITALL to fill the whole buffer before writing: that
   * lengthens the no-recv window during PFS crypto and can zero-window the sender
   * (zftpd: double-buffer + small RCVBUF stalls; single-buffer after each
   * write reopens the window within one write cycle).
   * A second buffer with a writer thread was tried on 13 Dec 2026 with a
   * 1 Gbit/s link and drives of 60 to 230 MB/s: no gain, the socket buffer
   * already receives during a write.
   */
  struct timeval tv;
  tv.tv_sec = UPLOAD_IDLE_TIMEOUT_S;
  tv.tv_usec = 0;
  (void)setsockopt(req->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

  while(!failed && remaining > 0) {
    if(job_cancelled()) {
      failed = 1;
      failure_errno = ECANCELED;
      snprintf(err, sizeof(err), "upload cancelled");
      break;
    }
    size_t want = remaining < UPLOAD_BUF_SIZE ? remaining : UPLOAD_BUF_SIZE;
    long r0 = monotonic_ms();
    ssize_t n = recv(req->fd, buf, want, 0);
    int recv_errno = n < 0 ? errno : 0;
    recv_ms += monotonic_ms() - r0;
    if(n < 0) {
      if(recv_errno == EINTR) continue;
      failed = receive_failed = 1;
      failure_errno = job_cancelled() ? ECANCELED :
          (recv_errno == EAGAIN || recv_errno == EWOULDBLOCK) ? ETIMEDOUT : recv_errno;
      snprintf(err, sizeof(err), "upload receive: %s", strerror(failure_errno));
      break;
    }
    if(n == 0) {
      failed = receive_failed = 1;
      errno = ECONNRESET;
      failure_errno = errno;
      snprintf(err, sizeof(err), "short upload");
      break;
    }
    remaining -= (size_t)n;
    atomic_fetch_add(&g_job.read_bytes, (long)n);

    long w0 = monotonic_ms();
    int write_rc = write_all_fd(out, buf, (size_t)n);
    if(!write_rc) write_rc = exfat_output_advance(&exfat, &out, (size_t)n);
    int write_error = write_rc ? errno : 0;
    write_ms += monotonic_ms() - w0;
    if(write_rc != 0) {
      failed = 1;
      failure_errno = write_error ? write_error : EIO;
      snprintf(err, sizeof(err), "write: %s", strerror(failure_errno));
      break;
    }
    bytes += (size_t)n;
    bytes_since_sync += (unsigned long long)n;
    atomic_fetch_add(&g_job.written_bytes, (long)n);
    atomic_fetch_add(&g_job.copied_bytes, (long)n);
    if(sync_writeback_checkpoint(out, &bytes_since_sync, &sync_ms,
                                 &sync_count) != 0) {
      failed = 1;
      failure_errno = errno ? errno : EIO;
      snprintf(err, sizeof(err), "fsync: %s", strerror(failure_errno));
      break;
    }
  }

  free(buf);
  int retain = resume.keep && (receive_failed || failure_errno == ECANCELED) &&
               bytes + resume.offset > 0 && bytes < content_size &&
               strlen(staging_path) < sizeof(resume.receipt.path);
  if(!failed || retain) {
    long sync_started = monotonic_ms();
    if(fsync(out) != 0) {
      retain = 0;
      failed = 1;
      failure_errno = errno ? errno : EIO;
      snprintf(err, sizeof(err), "fsync: %s", strerror(failure_errno));
    } else sync_count++;
    sync_ms += monotonic_ms() - sync_started;
  }
  if(!failed || retain) {
    struct stat written, named;
    if(fstat(out, &written) || lstat(staging_path, &named) ||
       !S_ISREG(named.st_mode) || named.st_dev != written.st_dev || named.st_ino != written.st_ino ||
       (uint64_t)written.st_size != resume.offset + bytes) {
      failed = 1;
      retain = 0;
      failure_errno = ESTALE;
      snprintf(err, sizeof(err), "Upload destination changed");
      /* A replacement at that name does not belong to this job. */
      staging_path[0] = 0;
    }
  }
  int close_rc = close(out);
  if(close_rc != 0 && (!failed || retain)) {
    retain = 0;
    failed = 1;
    failure_errno = errno;
    snprintf(err, sizeof(err), "close: %s", strerror(errno));
  }
  if(!failed && job_cancelled()) {
    failed = 1;
    failure_errno = ECANCELED;
    snprintf(err, sizeof(err), "upload cancelled");
  }
  if(!failed) {
    target_rc = upload_target_recheck(final_path, &original_target);
    if(target_rc) {
      failed = 1;
      failure_errno = -target_rc;
      snprintf(err, sizeof(err), "%s", target_rc == -EEXIST ? "destination already exists" :
               target_rc == -EAGAIN ? "upload destination changed during transfer" : strerror(-target_rc));
    }
  }
  if(!failed && rename(staging_path, final_path) != 0) {
    failed = 1;
    failure_errno = errno;
    snprintf(err, sizeof(err), "rename: %s", strerror(errno));
  }
  int saved_errno = failed ? (failure_errno ? failure_errno : EIO) : 0;
  long ended_ms = monotonic_ms();
  long elapsed_ms = ended_ms > started_ms ? ended_ms - started_ms : 0;
  struct stat upload_st;
  unsigned long destination_dev =
      stat(dir, &upload_st) == 0 ? (unsigned long)upload_st.st_dev : 0;
  pthread_mutex_lock(&g_job.lock);
  g_job.destination_dev = destination_dev;
  pthread_mutex_unlock(&g_job.lock);
  pthread_mutex_lock(&g_upload.lock);
  g_upload.elapsed_ms = elapsed_ms;
  g_upload.bytes = (unsigned long)bytes;
  g_upload.bytes_received = (unsigned long)(content_size - remaining);
  g_upload.declared_bytes = (unsigned long)content_size;
  g_upload.destination_dev = destination_dev;
  g_upload.error_code = saved_errno;
  g_upload.recv_ms = recv_ms;
  g_upload.write_ms = write_ms;
  g_upload.sync_ms = sync_ms;
  g_upload.sync_count = sync_count;
  g_upload.buffer_aligned = upload_buffer_aligned;
  snprintf(g_upload.upload_id, sizeof(g_upload.upload_id), "%s", upload_id);
  snprintf(g_upload.path, sizeof(g_upload.path), "%s", final_path);
  pthread_mutex_unlock(&g_upload.lock);
  double mbps = elapsed_ms > 0 ?
      ((double)bytes * 1000.0 / (double)elapsed_ms) / (1024.0 * 1024.0) : 0.0;
  bfpilot_log("upload end id=%s rc=%d errno=%d declared=%lu bytes_read=%lu bytes_written=%lu "
              "elapsed_ms=%ld average_mbps=%.2f recv_ms=%ld write_ms=%ld "
              "sync_ms=%ld sync_count=%u dst_dev=%lu buf_size=%u aligned=%d "
              "path=%s",
              *upload_id ? upload_id : "-", failed ? -1 : 0, saved_errno,
              (unsigned long)content_size, (unsigned long)(content_size - remaining),
              (unsigned long)bytes, elapsed_ms, mbps, recv_ms, write_ms,
              sync_ms, sync_count, destination_dev,
              (unsigned int)UPLOAD_BUF_SIZE, upload_buffer_aligned, final_path);

  if(failed) {
    if(receive_failed || saved_errno == ECANCELED) websrv_conn_set_keep_alive(0);
    else drain_body(req->fd, 0, remaining);
    if(retain && !upload_receipt_update(upload_id, UPLOAD_FAILED, UPLOAD_INTERRUPTED, staging_path)) {
      job_end(-1, UPLOAD_INTERRUPTED);
      return serve_error(req, 409, UPLOAD_INTERRUPTED);
    }
    local_upload_fail(upload_id, staging_path, saved_errno, err, sizeof(err));
    errno = saved_errno;
    return serve_error(req, saved_errno == ENOSPC ? 507 :
                       (saved_errno == EEXIST || target_rc == -EAGAIN) ? 409 : 500, err);
  }
  atomic_store(&g_job.done_files, 1);
  bfpilot_search_mark_stale("upload");
  int saved_receipt = upload_receipt_update(upload_id, UPLOAD_COMPLETE, NULL, "");
  job_end(0, NULL);
  if(saved_receipt)
    return serve_error(req, 502, "Upload was published. Its receipt could not be saved. Check the destination before retrying.");

  json_buf_t b = {0};
  if(json_append(&b, "{\"ok\":true,\"path\":") != 0 ||
     json_string(&b, final_path) != 0 ||
     json_appendf(&b,
                  ",\"uploadId\":\"%s\",\"size\":%lu,\"elapsedMs\":%ld,\"averageMBps\":%.2f,"
                  "\"recvMs\":%ld,\"writeMs\":%ld,\"syncMs\":%ld,"
                  "\"syncCount\":%u,\"bufferAligned\":%s,"
                  "\"destinationDev\":%lu,\"bufSize\":%u,"
                  "\"pathStyle\":\"zftpd-single-buffer-stor-2m\","
                  "\"keepAliveHint\":true}",
                  upload_id, (unsigned long)logical_size, elapsed_ms, mbps, recv_ms, write_ms,
                  sync_ms, sync_count,
                  upload_buffer_aligned ? "true" : "false", destination_dev,
                  (unsigned int)UPLOAD_BUF_SIZE) != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}
