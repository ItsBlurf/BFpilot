#include "kernel_guard.h"

#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifdef __PROSPERO__
#include <ps5/kernel.h>
#include <ps5/payload.h>
#endif

/* FreeBSD's IPV6_PKTINFO, spelled out because the host tests run on Linux. */
#define PS5_IPV6_PKTINFO 46
#define PKTINFO_BYTES 20
#define PIPE_SIZE_PLACEHOLDER 0x4000u

static pthread_mutex_t g_kernel_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_in_use;    /* a thread is between begin and end */
static atomic_int g_crashing;
static pthread_t g_user;       /* that thread; valid while g_in_use is set */

static int release_pipe(void);

int
bfpilot_kernel_pipe_release(int master_sock, int victim_sock,
                            unsigned long pipe_kaddr) {
  if(master_sock < 0 || victim_sock < 0 || (pipe_kaddr & 7) ||
     (pipe_kaddr >> 48) != 0xffff) return -EINVAL;

  /*
   * struct pipebuf: cnt +0, in +4, out +8, size +12, buffer +16 (8 bytes).
   * One 20-byte write from +4 covers in, out, size and the whole pointer.
   * The size stays non-zero on purpose: an all-zero IPV6_PKTINFO means "free
   * this option", and the kernel would then free the pipe itself. The last
   * word is the interface index and must be zero.
   */
  uint32_t aim[PKTINFO_BYTES / 4] = {0};
  uint32_t empty[PKTINFO_BYTES / 4] = {0, 0, PIPE_SIZE_PLACEHOLDER, 0, 0};
  uint64_t target = (uint64_t)pipe_kaddr + 4;
  memcpy(aim, &target, sizeof(target));
  if(setsockopt(master_sock, IPPROTO_IPV6, PS5_IPV6_PKTINFO, aim,
                sizeof(aim)))
    return errno ? -errno : -EIO;
  if(setsockopt(victim_sock, IPPROTO_IPV6, PS5_IPV6_PKTINFO, empty,
                sizeof(empty)))
    return errno ? -errno : -EIO;
  return 0;
}

#ifdef __PROSPERO__
static int g_hosted;  /* loaded inside another program instead of its own */

static int
release_pipe(void) {
  const payload_args_t *args = payload_get_args();
  if(!args || !args->rwpair) return -EINVAL;
  return bfpilot_kernel_pipe_release(args->rwpair[0], args->rwpair[1],
                                     (unsigned long)args->kpipe_addr);
}

static int
startup_check(void) {
  pthread_mutex_lock(&g_kernel_lock);
  /* The SDK's own test for "return to the host program instead of exiting". */
  g_hosted = kernel_dynlib_dlsym(-1, 0x2001, "sceKernelDlsym") != 0;
  int rc = release_pipe();
  pthread_mutex_unlock(&g_kernel_lock);
  return rc;
}

void
bfpilot_process_exit(int code) {
  fflush(stdout);
  fflush(stderr);
  if(g_hosted) payload_exit(code);
  /* payload_exit() would use the pipe again just before the process ends, and
     would run library teardown under threads that are still working. Holding
     the lock keeps another thread from starting kernel access now. */
  pthread_mutex_lock(&g_kernel_lock);
  _exit(code);
}
#else
static int
startup_check(void) {
  return 0;
}

static int
release_pipe(void) {
  return 0;
}

void
bfpilot_process_exit(int code) {
  exit(code);
}
#endif

void
bfpilot_kernel_guard_init(void) {
  int rc = startup_check();
  if(!rc) return;
  /* No worker or service may start if the initial safety check failed.
   * An ordinary exit could also be unsafe at this point. Stay idle until
   * the owner restarts the console, without spinning or retrying. */
  fprintf(stderr, "BFpilot: startup safety check failed (%d). Restart the console.\n", rc);
  fflush(stderr);
  for(;;) pause();
}

void
bfpilot_kernel_begin(void) {
  pthread_mutex_lock(&g_kernel_lock);
  g_user = pthread_self();
  atomic_store(&g_in_use, 1);
  /* Another thread crashed and the process is about to end: start nothing. */
  if(atomic_load(&g_crashing)) {
    atomic_store(&g_in_use, 0);
    for(;;) pause();
  }
}

int
bfpilot_kernel_end(void) {
  int rc = release_pipe();
  if(rc) rc = release_pipe();
  atomic_store(&g_in_use, 0);
  pthread_mutex_unlock(&g_kernel_lock);
  return rc;
}

int
bfpilot_kernel_crash_release(void) {
  atomic_store(&g_crashing, 1);
  for(int waited = 0; atomic_load(&g_in_use); waited += 10) {
    /* Only the thread using the pipe may release it: a release from outside
     * could land on the address that thread is aiming at. */
    if(pthread_equal(g_user, pthread_self())) return release_pipe();
    if(waited >= 2000) return -ETIMEDOUT;
    struct timespec pause_time = {0, 10 * 1000 * 1000};
    nanosleep(&pause_time, NULL);
  }
  return 0;
}
