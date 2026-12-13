/* Runs in run_host.sh's disposable mount namespace only. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "boot_marker.h"
#include "diag.h"
#include "paths.h"

static int syncs, fail_sync;
int __real_fsync(int fd);
int __wrap_fsync(int fd) {
  syncs++;
  if(fail_sync) { errno = EIO; return -1; }
  return __real_fsync(fd);
}

int __wrap_main(void) {
  assert(access("/data/.test-checkpoint", F_OK) == 0);
  bfpilot_boot_marker("host", "test");
  assert(syncs == 1);
  bfpilot_diag_init();
  bfpilot_log("ordinary");
  assert(syncs == 1);
  bfpilot_checkpoint("ready");
  assert(syncs == 2);
  fail_sync = 1;
  bfpilot_checkpoint("simulated fault");
  assert(syncs == 3 && bfpilot_diag_last_errno() == EIO);
  fail_sync = 0;
  assert(!truncate(BFPILOT_LOG_PATH, 2097153));
  assert(!close(open(BFPILOT_LOG_PATH ".old", O_CREAT | O_WRONLY, 0600)));
  bfpilot_checkpoint("rotated");
  struct stat st;
  assert(syncs == 4 && !stat(BFPILOT_LOG_PATH ".old", &st) && st.st_size == 2097153);
  assert(!unlink(BFPILOT_LOG_PATH));
  assert(!symlink(BFPILOT_LOG_PATH ".old", BFPILOT_LOG_PATH));
  bfpilot_log("must not follow");
  assert(!stat(BFPILOT_LOG_PATH ".old", &st) && st.st_size == 2097153);
  assert(!unlink(BFPILOT_LOG_PATH));
  assert(!link(BFPILOT_LOG_PATH ".old", BFPILOT_LOG_PATH));
  bfpilot_log("must not write to hard link");
  assert(!stat(BFPILOT_LOG_PATH ".old", &st) && st.st_size == 2097153);
  puts("checkpoint test passed");
  return 0;
}
