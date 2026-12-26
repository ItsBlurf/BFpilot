/* Integrated, asynchronous PKG installer for the all-in-one payload. */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "appinst_direct.h"
#include "diag.h"
#include "log_limit.h"
#include "notify.h"
#include "path_ops.h"
#include "paths.h"
#include "pkg_file.h"
#include "pkg_install.h"
#include "pkg_queue_store.h"
#include "pkg_worker_client.h"
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
#include "ntfs_mount.h"
#endif

#define BFPILOT_PKG_STATUS_MAX (16U * 1024U)
#define BFPILOT_PKG_RESULTS_PAGE 16U

static pthread_mutex_t g_pkg_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_pkg_busy;
static atomic_uint g_pkg_finished;
/* If the status file cannot be replaced, never serve an earlier item's
 * progress in place of this one. Only a failed save needs a memory copy. */
static char *g_pkg_unsaved_status;
static atomic_int g_pkg_status_failed;
/* AppInst reads the whole package before it answers: over 30 s for 200 GB on USB. */
#define PKG_WAITING "Waiting for the PS5 to accept this package. Large ones can take several minutes."
static int g_pkg_directory = -1;
static int g_pkg_owner = -1;
static int g_pkg_store_error;
static size_t g_pkg_current;
static bfpilot_pkg_queue_t g_pkg_queue;
static const char *const pkg_item_states[] = {
    "pending", "submitting", "accepted", "rejected", "unconfirmed", "unattempted"};

static void
pkg_log(const char *format, ...) {
  char message[1200];
  char line[1500];
  va_list args;
  va_start(args, format);
  vsnprintf(message, sizeof(message), format ? format : "", args);
  va_end(args);
  int length = snprintf(line, sizeof(line), "%ld pid=%ld %s\n",
                        (long)time(NULL), (long)getpid(), message);
  if(length < 0) return;
  if((size_t)length >= sizeof(line)) length = (int)sizeof(line) - 1;
  bfpilot_log("pkg: %s", message);
  (void)mkdir(BFPILOT_DATA_DIR, 0755);
  int fd = open(BFPILOT_PKG_LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0600);
  if(fd < 0) return;
  bfpilot_log_limit(fd, BFPILOT_PKG_LOG_PATH);
  size_t done = 0;
  while(done < (size_t)length) {
    ssize_t amount = write(fd, line + done, (size_t)length - done);
    if(amount < 0 && errno == EINTR) continue;
    if(amount <= 0) break;
    done += (size_t)amount;
  }
  close(fd);
}

static long long
pkg_monotonic_ms(void) {
  struct timespec now;
  if(clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -1;
  return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static long long
pkg_elapsed_ms(long long start) {
  long long end = pkg_monotonic_ms();
  return start >= 0 && end >= start ? end - start : -1;
}

/* Every source byte expands to at most twelve JSON bytes. */
static size_t
encode_json_string(char *output, const char *value) {
  char *cursor = output;
  *cursor++ = '"';
  for(const unsigned char *p = (const unsigned char *)(value ? value : "");
      *p; p++) {
    if(*p == '"' || *p == '\\') {
      *cursor++ = '\\';
      *cursor++ = (char)*p;
    } else if(*p == '\n') {
      *cursor++ = '\\'; *cursor++ = 'n';
    } else if(*p == '\r') {
      *cursor++ = '\\'; *cursor++ = 'r';
    } else if(*p == '\t') {
      *cursor++ = '\\'; *cursor++ = 't';
    } else if(*p < 0x20 || *p == 0x7f) {
      cursor += sprintf(cursor, "\\u%04x", *p);
    } else if(*p >= 0x80) {
      size_t utf8_length = bfpilot_utf8_sequence_length(p);
      if(utf8_length > 0) {
        memcpy(cursor, p, utf8_length);
        cursor += utf8_length;
        p += utf8_length - 1;
      } else {
        cursor += sprintf(cursor, "\\udb80\\udc%02x", *p);
      }
    } else {
      *cursor++ = (char)*p;
    }
  }
  *cursor++ = '"';
  return (size_t)(cursor - output);
}

static void
json_string(FILE *file, const char *value) {
  char encoded[12U * (BFPILOT_PKG_PATH_CAPACITY - 1) + 2U];
  size_t size = encode_json_string(encoded, value);
  (void)fwrite(encoded, 1, size, file);
}

static int
status_busy(const char *state) {
  return !strcmp(state, "queued") || !strcmp(state, "starting") || !strcmp(state, "submitting");
}

static int
write_status(const char *state, const char *path, const char *message,
             const char *content_id, const char *title_id, size_t package_count,
             size_t submitted, size_t failed, uint64_t total_bytes,
             size_t current_index, size_t unconfirmed, size_t not_attempted,
             unsigned int percent,
             const bfpilot_appinst_result_t *submit, int result) {
  (void)mkdir(BFPILOT_DATA_DIR, 0755);
  /* Only the queue owner writes here. Discard a stale temporary regular
   * file by name, without truncating its target or opening a FIFO. */
  struct stat tmp;
  if(!lstat(BFPILOT_PKG_STATUS_TMP, &tmp)) {
    if(!S_ISREG(tmp.st_mode) || tmp.st_nlink != 1) { errno = EINVAL; return -1; }
    if(unlink(BFPILOT_PKG_STATUS_TMP)) return -1;
  } else if(errno != ENOENT) return -1;
  int fd = open(BFPILOT_PKG_STATUS_TMP, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  if(fd < 0) return -1;
  FILE *file = fdopen(fd, "wb");
  if(!file) { int saved = errno; close(fd); unlink(BFPILOT_PKG_STATUS_TMP); errno = saved; return -1; }
  fputs("{\"ok\":true,\"state\":", file);
  json_string(file, state);
  fputs(",\"queueId\":", file);
  json_string(file, g_pkg_queue.id);
  fputs(",\"path\":", file);
  json_string(file, path);
  fputs(",\"message\":", file);
  json_string(file, message);
  fputs(",\"contentId\":", file);
  json_string(file, content_id);
  fputs(",\"titleId\":", file);
  json_string(file, title_id);
  fputs(",\"method\":", file);
  json_string(file, submit && submit->used_embedded_worker
      ? "embedded-worker" : "");
  fprintf(file,
          ",\"busy\":%s,\"packageCount\":%lu,\"submitted\":%lu,"
          "\"completed\":0,\"failed\":%lu,\"percent\":%u,"
          "\"currentIndex\":%lu,\"unconfirmed\":%lu,\"notAttempted\":%lu,"
          "\"downloadedBytes\":0,\"totalBytes\":%llu,"
          "\"result\":%d,\"resultHex\":\"0x%08x\","
          "\"firmwareMajor\":%d,\"authIdResult\":%d,\"initResult\":%d,"
          "\"primaryResult\":%d,\"fallbackResult\":%d,"
          "\"embeddedWorker\":%s,"
          "\"restoreAuthIdResult\":%d,\"updatedAt\":%ld,\"pid\":%ld}\n",
          status_busy(state) ? "true" : "false",
          (unsigned long)package_count, (unsigned long)submitted,
          (unsigned long)failed, percent,
          (unsigned long)current_index,
          (unsigned long)unconfirmed, (unsigned long)not_attempted,
          (unsigned long long)total_bytes, result, (unsigned int)result,
          submit ? submit->firmware_major : 0,
          submit ? submit->authid_result : 0,
          submit ? submit->init_result : 0,
          submit ? submit->primary_result : 0,
          submit ? submit->fallback_result : 0,
          submit && submit->used_embedded_worker ? "true" : "false",
          submit ? submit->restore_authid_result : 0,
          (long)time(NULL), (long)getpid());
  int saved_errno = 0;
  if(ferror(file)) saved_errno = EIO;
  else if(fflush(file) != 0 || fsync(fileno(file)) != 0) saved_errno = errno;
  if(fclose(file) != 0 && !saved_errno) saved_errno = errno;
  if(saved_errno) {
    (void)unlink(BFPILOT_PKG_STATUS_TMP);
    errno = saved_errno;
    return -1;
  }
  if(rename(BFPILOT_PKG_STATUS_TMP, BFPILOT_PKG_STATUS_PATH) != 0) {
    saved_errno = errno;
    (void)unlink(BFPILOT_PKG_STATUS_TMP);
    errno = saved_errno;
    return -1;
  }
  return 0;
}

static const char *
base_name(const char *path) {
  const char *slash = strrchr(path, '/');
  return slash && slash[1] ? slash + 1 : path;
}

static void
title_id_from_content_id(const char *content_id, char *title_id,
                         size_t title_id_size) {
  if(!title_id || title_id_size == 0) return;
  title_id[0] = 0;
  const char *dash = content_id ? strchr(content_id, '-') : NULL;
  const char *underscore = dash ? strchr(dash + 1, '_') : NULL;
  if(!dash || !underscore || underscore <= dash + 1) return;
  size_t length = (size_t)(underscore - (dash + 1));
  if(length < 5 || length >= title_id_size) return;
  for(size_t i = 0; i < length; i++) {
    unsigned char c = (unsigned char)dash[1 + i];
    if(!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return;
  }
  memcpy(title_id, dash + 1, length);
  title_id[length] = 0;
}

/* A damaged record of earlier installs must not block new ones for good. */
static int
load_queue(void) {
  int rc = bfpilot_pkg_queue_load(g_pkg_directory, &g_pkg_queue);
  if(rc == -EPROTO) {
    int moved = bfpilot_pkg_queue_set_aside(g_pkg_directory);
    pkg_log("phase=journal-damaged setAside=%d", moved);
    if(!moved) rc = bfpilot_pkg_queue_load(g_pkg_directory, &g_pkg_queue);
  }
  g_pkg_store_error = rc;
  return rc;
}

static int
open_queue(void) {
  if(g_pkg_directory >= 0) {
    /* Once the worker has ended, a full drive or a read error may be over. */
    if(!g_pkg_store_error || bfpilot_pkg_is_busy()) return g_pkg_store_error;
    if(g_pkg_store_error != -EACCES) return load_queue();
    /* The records became public during the last run. Open the store again,
     * which keeps them aside. */
    close(g_pkg_owner);
    close(g_pkg_directory);
    g_pkg_owner = g_pkg_directory = -1;
  }
  if(mkdir(BFPILOT_DATA_DIR, 0755) && errno != EEXIST) return -errno;
  char directory[sizeof(BFPILOT_DATA_DIR) + 10];
  int length = snprintf(directory, sizeof(directory), "%s/pkg-queue", BFPILOT_DATA_DIR);
  if(length < 0 || (size_t)length >= sizeof(directory)) return -ENAMETOOLONG;
  int rc = bfpilot_pkg_queue_open(directory, &g_pkg_directory, &g_pkg_owner);
  return rc ? rc : load_queue();
}

typedef struct pkg_totals {
  uint64_t bytes;
  size_t accepted;
  size_t rejected;
  size_t unconfirmed;
  size_t pending;
  size_t submitting;
  size_t unattempted;
} pkg_totals_t;

static pkg_totals_t
queue_totals(void) {
  pkg_totals_t totals = {0};
  for(size_t i = 0; i < g_pkg_queue.count; i++) {
    const bfpilot_pkg_item_t *item = g_pkg_queue.items + i;
    totals.bytes += item->info.size;
    totals.accepted += item->state == BFPILOT_PKG_ITEM_ACCEPTED;
    totals.rejected += item->state == BFPILOT_PKG_ITEM_REJECTED;
    totals.unconfirmed += item->state == BFPILOT_PKG_ITEM_UNCONFIRMED;
    totals.pending += item->state == BFPILOT_PKG_ITEM_PENDING;
    totals.submitting += item->state == BFPILOT_PKG_ITEM_SUBMITTING;
    totals.unattempted += item->state == BFPILOT_PKG_ITEM_UNATTEMPTED;
  }
  return totals;
}

static void
publish_progress(const char *state, const char *message, size_t progress,
                 const bfpilot_appinst_result_t *submit, int result) {
  const bfpilot_pkg_item_t *item = g_pkg_queue.items + g_pkg_current;
  pkg_totals_t totals = queue_totals();
  const char *content_id = item->info.content_id[0] || !submit
      ? item->info.content_id : submit->content_id;
  char title_id[sizeof(item->info.title_id)];
  snprintf(title_id, sizeof(title_id), "%s", item->info.title_id);
  if(!title_id[0]) title_id_from_content_id(content_id, title_id, sizeof(title_id));
  int terminal = !strcmp(state, "stopped") || !strcmp(state, "error");
  size_t unconfirmed = totals.unconfirmed + (terminal ? totals.submitting : 0);
  size_t not_attempted = totals.unattempted + (terminal ? totals.pending : 0);
  unsigned int percent = (unsigned int)(progress * 100U / g_pkg_queue.count);
  g_pkg_status_failed = write_status(state, item->path, message, content_id, title_id,
      g_pkg_queue.count, totals.accepted, totals.rejected, totals.bytes,
      g_pkg_current + 1, unconfirmed, not_attempted, percent, submit, result) != 0;
  free(g_pkg_unsaved_status);
  g_pkg_unsaved_status = NULL;
  if(!g_pkg_status_failed) return;
  pkg_log("queue=%s item=%lu phase=status-write state=%s errno=%d",
          g_pkg_queue.id, (unsigned long)(g_pkg_current + 1), state, errno);
  /* The queue journal remains authoritative. Keep the live progress fields
   * available even on a full disk, without another write attempt. */
  char *body = malloc(BFPILOT_PKG_STATUS_MAX);
  if(!body) return;
  int n = snprintf(body, BFPILOT_PKG_STATUS_MAX,
      "{\"ok\":true,\"state\":\"%s\",\"queueId\":\"%s\",\"busy\":%s,"
      "\"packageCount\":%lu,\"submitted\":%lu,\"completed\":0,\"failed\":%lu,"
      "\"currentIndex\":%lu,\"unconfirmed\":%lu,\"notAttempted\":%lu,"
      "\"percent\":%u,\"totalBytes\":%llu,\"message\":",
      state, g_pkg_queue.id, status_busy(state) ? "true" : "false",
      (unsigned long)g_pkg_queue.count, (unsigned long)totals.accepted,
      (unsigned long)totals.rejected, (unsigned long)g_pkg_current + 1,
      (unsigned long)unconfirmed, (unsigned long)not_attempted,
      percent, (unsigned long long)totals.bytes);
  if(n < 0 || (size_t)n + 12U * (strlen(message) + strlen(item->path)) + 16U > BFPILOT_PKG_STATUS_MAX) {
    free(body);
    return;
  }
  char *p = body + n;
  p += encode_json_string(p, message);
  p += sprintf(p, ",\"path\":");
  p += encode_json_string(p, item->path);
  strcpy(p, "}\n");
  g_pkg_unsaved_status = body;
}

static void *
pkg_worker(void *argument) {
  (void)argument;
  bfpilot_appinst_result_t submit = {0};
  size_t index = 0;
  int result = 0;
  long long worker_start = pkg_monotonic_ms();
  bfpilot_notify("BFpilot PKG installer", "Submitting package queue");

  pthread_mutex_lock(&g_pkg_lock);
  while(index < g_pkg_queue.count && !g_pkg_store_error) {
    g_pkg_current = index;
    bfpilot_pkg_item_t item = g_pkg_queue.items[index];
    publish_progress("submitting", PKG_WAITING,
                     index, NULL, 0);
    pkg_log("queue=%s item=%lu phase=validate bytes=%llu",
            g_pkg_queue.id, (unsigned long)(index + 1),
            (unsigned long long)item.info.size);
    pthread_mutex_unlock(&g_pkg_lock);

    memset(&submit, 0, sizeof(submit));
    bfpilot_pkg_file_info_t current;
    long long validation_start = pkg_monotonic_ms();
    int validation_result = bfpilot_pkg_file_validate(item.path, &current, NULL, 0);
    long long validation_ms = pkg_elapsed_ms(validation_start);
    long long submit_ms = -1;
    result = validation_result || current.size != item.info.size ||
        strcmp(current.content_id, item.info.content_id) != 0 ? -ESTALE : 0;

    pthread_mutex_lock(&g_pkg_lock);
    if(g_pkg_store_error) break;
    if(result)
      pkg_log("queue=%s item=%lu phase=selection-changed rc=%d validationMs=%lld",
              g_pkg_queue.id, (unsigned long)(index + 1), validation_result, validation_ms);
    bfpilot_pkg_item_state_t state = BFPILOT_PKG_ITEM_REJECTED;
    if(!result) {
      g_pkg_store_error = bfpilot_pkg_queue_record(g_pkg_directory, &g_pkg_queue,
                                                   index, BFPILOT_PKG_ITEM_SUBMITTING, 0);
      if(g_pkg_store_error) {
        pkg_log("queue=%s item=%lu phase=journal-before-submit rc=%d",
                g_pkg_queue.id, (unsigned long)(index + 1), g_pkg_store_error);
        break;
      }
      pkg_log("queue=%s item=%lu phase=appinst-submit validationMs=%lld",
              g_pkg_queue.id, (unsigned long)(index + 1), validation_ms);
      pthread_mutex_unlock(&g_pkg_lock);
      long long submit_start = pkg_monotonic_ms();
      result = bfpilot_appinst_install_pkg(item.path, base_name(item.path), &submit);
      submit_ms = pkg_elapsed_ms(submit_start);
      pthread_mutex_lock(&g_pkg_lock);
      if(!result) state = BFPILOT_PKG_ITEM_ACCEPTED;
      else if(submit.pkg_outcome == BFPILOT_PKG_OUTCOME_UNCONFIRMED)
        state = BFPILOT_PKG_ITEM_UNCONFIRMED;
      else if(submit.pkg_outcome == BFPILOT_PKG_OUTCOME_WORKER_TIMEOUT)
        state = BFPILOT_PKG_ITEM_UNATTEMPTED;
      if(item.info.content_id[0] && submit.content_id[0] &&
         strcmp(item.info.content_id, submit.content_id) != 0)
        pkg_log("queue=%s item=%lu phase=content-id-mismatch expected=%s actual=%s",
                g_pkg_queue.id, (unsigned long)(index + 1), item.info.content_id, submit.content_id);
    }

    if(!g_pkg_store_error)
      g_pkg_store_error = bfpilot_pkg_queue_record(g_pkg_directory, &g_pkg_queue,
                                                   index, state, result);
    pkg_log("queue=%s item=%lu phase=item-result state=%s cid=%s title=%s "
            "validationMs=%lld appInstMs=%lld worker=%d outcome=%d rc=0x%08x "
            "init=0x%08x primary=0x%08x fallback=0x%08x journal=%d",
            g_pkg_queue.id, (unsigned long)(index + 1), pkg_item_states[state],
            item.info.content_id, item.info.title_id, validation_ms, submit_ms,
            submit.used_embedded_worker, submit.pkg_outcome, (unsigned int)result,
            (unsigned int)submit.init_result, (unsigned int)submit.primary_result,
            (unsigned int)submit.fallback_result, g_pkg_store_error);
    ++index;
    if(submit.pkg_outcome != BFPILOT_PKG_OUTCOME_KNOWN) break;
  }

  pkg_totals_t totals = queue_totals();
  int stopped = g_pkg_store_error || submit.pkg_outcome != BFPILOT_PKG_OUTCOME_KNOWN;
  const char *state = stopped ? "stopped" :
      !totals.rejected ? "accepted" : !totals.accepted ? "error" : "completed_with_errors";
  const char *message;
  if(g_pkg_store_error) {
    result = g_pkg_store_error;
    message = "Could not save the package queue; check PS5 notifications and Logs before retrying";
  } else if(submit.pkg_outcome == BFPILOT_PKG_OUTCOME_UNCONFIRMED) {
    message = "AppInst did not confirm submission; check PS5 notifications before retrying";
  } else if(stopped) {
    message = BFPILOT_PKG_INSTALLER_BUSY;
  } else if(!totals.rejected) {
    message = "AppInst accepted the queue; monitor PS5 notifications";
  } else if(!totals.accepted && result == -EBUSY) {
    message = "An earlier BFpilot is still serving a package from the network. Let that installation finish or restart the PS5, then try again.";
  } else {
    message = "Package submissions failed; see Logs for details";
  }
  publish_progress(state, message, index, &submit, result);
  pkg_log("queue=%s phase=terminal state=%s count=%lu submitted=%lu failed=%lu "
          "unconfirmed=%lu notAttempted=%lu item=%lu elapsedMs=%lld rc=0x%08x journal=%d",
          g_pkg_queue.id, state, (unsigned long)g_pkg_queue.count,
          (unsigned long)totals.accepted, (unsigned long)totals.rejected,
          (unsigned long)(totals.unconfirmed + (stopped ? totals.submitting : 0)),
          (unsigned long)(totals.unattempted + (stopped ? totals.pending : 0)),
          (unsigned long)(g_pkg_current + 1), pkg_elapsed_ms(worker_start),
          (unsigned int)result, g_pkg_store_error);
  atomic_fetch_add(&g_pkg_finished, 1);
  atomic_store(&g_pkg_busy, 0);
  pthread_mutex_unlock(&g_pkg_lock);
  bfpilot_notify("BFpilot PKG installer", message);
  return NULL;
}

static int
start_pkg_thread(void) {
  pthread_t thread;
  pthread_attr_t attr;
  int configured = pthread_attr_init(&attr) == 0;
  if(configured) (void)pthread_attr_setstacksize(&attr, 512U * 1024U);
  int rc = pthread_create(&thread, configured ? &attr : NULL, pkg_worker, NULL);
  if(configured) pthread_attr_destroy(&attr);
  if(rc) return -rc;
  pthread_detach(thread);
  return 0;
}

static int
prepare_pkg_items(const char *const *paths, size_t count, bfpilot_pkg_item_t *items,
                  char *error, size_t error_size) {
  for(size_t i = 0; i < count; i++) {
    const char *extension = paths[i] ? strrchr(paths[i], '.') : NULL;
    int safe = bfpilot_path_is_safe(paths[i]);
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
    if(!safe)
      safe = bfpilot_ntfs_root_length(paths[i], 1) != 0;
#endif
    if(!safe || !extension ||
       strcasecmp(extension, ".pkg") || strlen(paths[i]) >= sizeof(items[i].path)) {
      snprintf(error, error_size, "selection %lu is not a valid .pkg path",
               (unsigned long)(i + 1));
      return -EINVAL;
    }
    for(size_t j = 0; j < i; j++) {
      if(!strcmp(paths[i], items[j].path)) {
        snprintf(error, error_size, "selection %lu duplicates an earlier PKG",
                 (unsigned long)(i + 1));
        return -EINVAL;
      }
    }
    memcpy(items[i].path, paths[i], strlen(paths[i]) + 1);
    int rc = bfpilot_pkg_file_validate(paths[i], &items[i].info, error, error_size);
    if(rc) return rc;
    if(bfpilot_pkg_file_is_system(&items[i].info)) {
      snprintf(error, error_size, "NPXS system packages are not supported");
      return -ENOTSUP;
    }
  }
  return 0;
}

static int
admit_pkg_items(bfpilot_pkg_item_t *items, size_t count, const char *retry_ack,
                bfpilot_pkg_admission_t *admission) {
  int rc = open_queue();
  if(rc) return rc;
  int active = bfpilot_pkg_is_busy();
  if(retry_ack && retry_ack[0] && strcmp(g_pkg_queue.id, retry_ack)) return -ESTALE;
  size_t added = 0;
  uint64_t bytes = active ? queue_totals().bytes : 0;
  for(size_t i = 0; i < count; i++) {
    size_t j = 0;
    if(active) {
      for(; j < g_pkg_queue.count; j++)
        if(!strcmp(items[i].path, g_pkg_queue.items[j].path)) break;
    }
    if(active && j != g_pkg_queue.count) continue;
    if(UINT64_MAX - bytes < items[i].info.size) return -EOVERFLOW;
    bytes += items[i].info.size;
    if(added != i) items[added] = items[i];
    ++added;
  }
  memcpy(admission->id, g_pkg_queue.id, sizeof(admission->id));
  if(!active && g_pkg_queue.count) {
    for(size_t i = 0; i < g_pkg_queue.count; i++) {
      bfpilot_pkg_item_state_t state = g_pkg_queue.items[i].state;
      if((state == BFPILOT_PKG_ITEM_UNCONFIRMED || state == BFPILOT_PKG_ITEM_SUBMITTING) &&
         (!retry_ack || strcmp(admission->id, retry_ack)))
        return -EALREADY;
    }
  }
  if(added) {
    rc = bfpilot_pkg_queue_add(g_pkg_directory, &g_pkg_queue, items, added, !active);
    if(rc) {
      /* An append I/O error can leave an uncertain journal tail. */
      if(active && rc != -E2BIG && rc != -ENOMEM) g_pkg_store_error = rc;
      return rc;
    }
  }
  memcpy(admission->id, g_pkg_queue.id, sizeof(admission->id));
  admission->added = added;
  admission->count = g_pkg_queue.count;
  pkg_log("queue=%s phase=admitted appended=%d count=%lu added=%lu duplicates=%lu bytes=%llu",
          g_pkg_queue.id, active, (unsigned long)g_pkg_queue.count, (unsigned long)added,
          (unsigned long)(count - added), (unsigned long long)bytes);

  if(active) {
    if(added) publish_progress("submitting", PKG_WAITING,
                               g_pkg_current, NULL, 0);
    return 0;
  }
  g_pkg_current = 0;
  publish_progress("queued", "Waiting for direct AppInst submission", 0, NULL, 0);
  atomic_store(&g_pkg_busy, 1);
  rc = start_pkg_thread();
  if(rc) {
    publish_progress("error", "Could not start integrated PKG worker", 0, NULL, rc);
    pkg_log("queue=%s phase=worker-start rc=%d", g_pkg_queue.id, rc);
    atomic_store(&g_pkg_busy, 0);
  }
  return rc;
}

int
bfpilot_pkg_install_start(const char *const *paths, size_t path_count,
                          const char *retry_ack, bfpilot_pkg_admission_t *admission,
                          char *error, size_t error_size) {
  if(error && error_size) error[0] = 0;
  if(!paths || !admission || !path_count || path_count > BFPILOT_PKG_MAX_PATHS) {
    snprintf(error, error_size, "select between 1 and %u PKG files", BFPILOT_PKG_MAX_PATHS);
    return -EINVAL;
  }
  unsigned int finished = atomic_load(&g_pkg_finished);
  memset(admission, 0, sizeof(*admission));
  bfpilot_pkg_item_t *items = calloc(path_count, sizeof(*items));
  if(!items) return -ENOMEM;
  int rc = prepare_pkg_items(paths, path_count, items, error, error_size);
  if(!rc) {
    pthread_mutex_lock(&g_pkg_lock);
    /* A second request can arrive while AppInst is busy and finish checking
     * remote files after the first queue ends. Never replay its selections.
     * A distinct batch may still start when the previous queue has finished. */
    unsigned int ended = atomic_load(&g_pkg_finished) - finished;
    if(ended) {
      if(ended > 1 || bfpilot_pkg_is_busy()) rc = -ESTALE;
      for(size_t i = 0; !rc && i < path_count; i++)
        for(size_t j = 0; j < g_pkg_queue.count; j++)
          if(!strcmp(items[i].path, g_pkg_queue.items[j].path)) { rc = -ESTALE; break; }
      if(rc) snprintf(error, error_size, "The package queue changed. Check Results before retrying.");
    }
    if(!rc) rc = admit_pkg_items(items, path_count, retry_ack, admission);
    pthread_mutex_unlock(&g_pkg_lock);
  }
  free(items);
  return rc;
}

int
bfpilot_pkg_status_request(const http_request_t *req) {
  static const char state_prefix[] = "{\"ok\":true,\"state\":\"";
  static const char interrupted[] =
      "{\"ok\":true,\"state\":\"interrupted\",\"busy\":false,"
      "\"message\":\"BFpilot could not confirm the final queue result. "
      "Check PS5 notifications and Logs before retrying.\",\"lastKnown\":";
  /* Normal polling never waits on journal writes or queue admission. */
  if(atomic_load(&g_pkg_status_failed)) {
    pthread_mutex_lock(&g_pkg_lock);
    int failed = atomic_load(&g_pkg_status_failed);
    char *status = failed && g_pkg_unsaved_status ? strdup(g_pkg_unsaved_status) : NULL;
    pthread_mutex_unlock(&g_pkg_lock);
    if(failed) {
      if(!status) return websrv_send_error_json(req->fd, 500, "out of memory");
      int rc = websrv_send_text(req->fd, 200, "application/json", status);
      free(status);
      return rc;
    }
  }
  int busy_on_open = bfpilot_pkg_is_busy();
  struct stat st;
  int flags = O_RDONLY;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  int fd = open(BFPILOT_PKG_STATUS_PATH, flags);
  if(fd < 0) {
    return websrv_send_text(req->fd, 200, "application/json",
        atomic_load(&g_pkg_busy)
          ? "{\"ok\":true,\"state\":\"starting\",\"busy\":true}"
          : "{\"ok\":true,\"state\":\"idle\",\"busy\":false}");
  }
  if(fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
     st.st_size > (off_t)BFPILOT_PKG_STATUS_MAX) {
    close(fd);
    return websrv_send_error_json(req->fd, 500, "invalid PKG status file");
  }
  size_t size = (size_t)st.st_size;
  char *body = malloc(size + sizeof(interrupted));
  if(!body) {
    close(fd);
    return websrv_send_error_json(req->fd, 500, "out of memory");
  }
  size_t used = 0;
  while(used < size) {
    ssize_t got = read(fd, body + used, size - used);
    if(got < 0) {
      if(errno == EINTR) continue;
      free(body);
      close(fd);
      return websrv_send_error_json(req->fd, 500, strerror(errno));
    }
    if(got == 0) break;
    used += (size_t)got;
  }
  close(fd);
  if(used != size) {
    free(body);
    return websrv_send_error_json(req->fd, 500, "truncated PKG status file");
  }
  body[used] = 0;
  /* An old active record describes history once there is no live queue.
   * Leave the snapshot untouched and never replay submissions. */
  if(!busy_on_open && !bfpilot_pkg_is_busy() &&
     !strncmp(body, state_prefix, sizeof(state_prefix) - 1)) {
    const char *state = body + sizeof(state_prefix) - 1;
    if(!strncmp(state, "queued\"", 7) || !strncmp(state, "starting\"", 9) ||
       !strncmp(state, "submitting\"", 11)) {
      size_t prefix_size = sizeof(interrupted) - 1;
      memmove(body + prefix_size, body, used);
      memcpy(body, interrupted, prefix_size);
      used += prefix_size;
      body[used++] = '}';
    }
  }
  int result = websrv_send(req->fd, 200, "application/json", body, used);
  free(body);
  return result;
}

int
bfpilot_pkg_results_request(const http_request_t *req) {
  char requested_id[BFPILOT_PKG_QUEUE_ID_CAPACITY] = "";
  char offset_text[16];
  size_t offset = 0;
  errno = 0;
  if(websrv_get_query_arg(req, "offset", offset_text, sizeof(offset_text))) {
    if(!offset_text[0] ||
       strspn(offset_text, "0123456789") != strlen(offset_text))
      return websrv_send_error_json(req->fd, 400, "invalid package results offset");
    unsigned long parsed = strtoul(offset_text, NULL, 10);
    if(parsed > BFPILOT_PKG_MAX_PATHS)
      return websrv_send_error_json(req->fd, 400, "invalid package results offset");
    offset = (size_t)parsed;
  } else if(errno) {
    return websrv_send_error_json(req->fd, 400, "invalid package results offset");
  }
  errno = 0;
  if(!websrv_get_query_arg(req, "id", requested_id, sizeof(requested_id)) && errno)
    return websrv_send_error_json(req->fd, 400, "invalid package queue ID");
  pthread_mutex_lock(&g_pkg_lock);
  int rc = open_queue();
  if(rc && !g_pkg_queue.count) {
    pthread_mutex_unlock(&g_pkg_lock);
    return websrv_send_error_json(req->fd, 503, "package results are unavailable");
  }
  if(requested_id[0] && strcmp(requested_id, g_pkg_queue.id)) {
    pthread_mutex_unlock(&g_pkg_lock);
    return websrv_send_error_json(req->fd, 409, "a new package queue replaced these results");
  }

  size_t capacity = 256U + BFPILOT_PKG_RESULTS_PAGE *
      (192U + 12U * (BFPILOT_PKG_PATH_CAPACITY + sizeof(g_pkg_queue.items[0].info.content_id)));
  char *body = malloc(capacity);
  if(!body) {
    pthread_mutex_unlock(&g_pkg_lock);
    return websrv_send_error_json(req->fd, 500, "could not create package results");
  }
  int busy = bfpilot_pkg_is_busy();
  if(offset > g_pkg_queue.count) offset = g_pkg_queue.count;
  size_t end = offset + BFPILOT_PKG_RESULTS_PAGE;
  if(end > g_pkg_queue.count) end = g_pkg_queue.count;
  char *cursor = body;
  cursor += sprintf(cursor, "{\"ok\":true,\"queueId\":\"%s\",\"count\":%lu,"
                "\"offset\":%lu,\"previousOffset\":%lu,\"nextOffset\":",
          g_pkg_queue.id, (unsigned long)g_pkg_queue.count, (unsigned long)offset,
          (unsigned long)(offset > BFPILOT_PKG_RESULTS_PAGE ? offset - BFPILOT_PKG_RESULTS_PAGE : 0));
  if(end < g_pkg_queue.count) cursor += sprintf(cursor, "%lu", (unsigned long)end);
  else cursor += sprintf(cursor, "null");
  cursor += sprintf(cursor, ",\"items\":[");
  for(size_t i = offset; i < end; i++) {
    const bfpilot_pkg_item_t *item = g_pkg_queue.items + i;
    bfpilot_pkg_item_state_t state = item->state;
    if(!busy && state == BFPILOT_PKG_ITEM_SUBMITTING) state = BFPILOT_PKG_ITEM_UNCONFIRMED;
    if(!busy && state == BFPILOT_PKG_ITEM_PENDING) state = BFPILOT_PKG_ITEM_UNATTEMPTED;
    if(i != offset) *cursor++ = ',';
    cursor += sprintf(cursor, "{\"id\":\"%s:%lu\",\"position\":%lu,\"state\":\"%s\","
                  "\"result\":\"0x%08x\",\"path\":",
            g_pkg_queue.id, (unsigned long)i + 1, (unsigned long)i + 1,
            pkg_item_states[state], (unsigned int)item->result);
    cursor += encode_json_string(cursor, item->path);
    cursor += sprintf(cursor, ",\"contentId\":");
    cursor += encode_json_string(cursor, item->info.content_id);
    *cursor++ = '}';
  }
  cursor += sprintf(cursor, "]}");
  pthread_mutex_unlock(&g_pkg_lock);
  int result = websrv_send(req->fd, 200, "application/json", body, (size_t)(cursor - body));
  free(body);
  return result;
}

int
bfpilot_pkg_is_busy(void) {
  return atomic_load(&g_pkg_busy) != 0;
}
