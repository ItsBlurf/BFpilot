/* Counts a folder while its copy already runs. The page can then show a
 * percentage, and a copy that cannot fit stops early instead of at the end.
 * A missing count is harmless unless the drive itself reports a fault. */
#include "fs_errors.h"

static void copy_plan_fault(int error) {
  if(!bfpilot_fs_fatal(error)) return;
  job_set_error("Drive error while counting files: %s", strerror(error));
  atomic_store(&g_job.cancel, 1);
}
struct copy_plan {
  pthread_t  thread;
  int        started;
  atomic_int stop;
  dev_t      device;
  char       source[1024];
  char       room[1024]; /* local destination folder, or empty */
  long       bytes, files;
};

static int copy_plan_cancelled(void *context) {
  struct copy_plan *plan = context;
  return atomic_load(&plan->stop) || job_cancelled();
}

static int copy_plan_entry(const char *path, const char *relative,
                           const struct stat *st, void *context) {
  (void)path;
  (void)relative;
  struct copy_plan *plan = context;
  if(!S_ISREG(st->st_mode)) return 0;
  if(plan->files == INT_MAX || st->st_size < 0 ||
     st->st_size > LONG_MAX - plan->bytes) return -EOVERFLOW;
  plan->files++;
  plan->bytes += (long)st->st_size;
  return 0;
}

static void copy_plan_ready(long files, long bytes) {
  atomic_store(&g_job.plan_bytes, bytes);
  atomic_store(&g_job.plan_files, (int)files);
}

static void *copy_plan_thread(void *context) {
  struct copy_plan *plan = context;
  int rc;
  if(bfpilot_smb_path(plan->source)) {
    bfpilot_io_t *endpoint = NULL;
    rc = bfpilot_io_endpoint(plan->source, &endpoint);
    if(!rc) rc = bfpilot_io_walk(endpoint, plan->source, 0, copy_plan_entry,
                                 copy_plan_cancelled, plan);
    bfpilot_io_end(endpoint);
  } else rc = bfpilot_tree_walk(plan->source, plan->device, copy_plan_entry,
                                copy_plan_cancelled, plan);
  if(rc) copy_plan_fault(-rc);
  if(rc || copy_plan_cancelled(plan)) return NULL;
  copy_plan_ready(plan->files, plan->bytes);

  /* Files already started have passed their own check and may have reserved
   * their space, so compare only what comes after them. Free space is read
   * first: anything that starts in between makes this check milder. */
  unsigned long long available;
  if(!plan->room[0]) return NULL;
  if(check_free_space_for_bytes(plan->room, 1, &available) < 0) {
    copy_plan_fault(errno);
    return NULL;
  }
  long left = plan->bytes - atomic_load(&g_job.total_bytes);
  if(left > 0 && (unsigned long long)left > available && !copy_plan_cancelled(plan)) {
    int large = left >= 1000000000L;
    double unit = large ? 1e9 : 1e6;
    job_set_error("Not enough free space: %.1f %s more needed, %.1f %s free",
                  (double)left / unit, large ? "GB" : "MB",
                  (double)available / unit, large ? "GB" : "MB");
    atomic_store(&g_job.cancel, 1);
  }
  return NULL;
}

static void copy_plan_start(struct copy_plan *plan, const char *source,
                            const struct stat *st, const char *room) {
  memset(plan, 0, sizeof(*plan));
  if(S_ISREG(st->st_mode)) {
    copy_plan_ready(1, (long)st->st_size);
    return;
  }
  /* Do not run a second directory reader on a USB drive. Report bytes,
   * speed and completed files from the actual copy. A single file still
   * has its size immediately. FTP and WebDAV also avoid duplicate walks. */
  if(!S_ISDIR(st->st_mode) || !strncmp(source, "/mnt/usb", 8) ||
     path_starts_with_root(source, "/mnt/ext0") ||
     (bfpilot_io_virtual_path(source) && !bfpilot_smb_path(source))) return;
  snprintf(plan->source, sizeof(plan->source), "%s", source);
  if(!bfpilot_io_virtual_path(room)) snprintf(plan->room, sizeof(plan->room), "%s", room);
  plan->device = st->st_dev;
  plan->started = pthread_create(&plan->thread, NULL, copy_plan_thread, plan) == 0;
}

static void copy_plan_finish(struct copy_plan *plan) {
  if(!plan->started) return;
  atomic_store(&plan->stop, 1);
  pthread_join(plan->thread, NULL);
  plan->started = 0;
}
