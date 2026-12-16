/* Run against the host server objects. No console or external connections. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "autoload.h"
#include "websrv.h"

int bfpilot_pkg_worker_stop(void);
static int fail_alloc, connections, replacement = -1;
static char message[256];

void *__real_calloc(size_t, size_t);
void *__wrap_calloc(size_t n, size_t size) {
  if(fail_alloc) { fail_alloc = 0; errno = ENOMEM; return NULL; }
  return __real_calloc(n, size);
}

void __wrap_bfpilot_log(const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vsnprintf(message, sizeof(message), fmt, args);
  va_end(args);
}

int __wrap_connect(int fd, const struct sockaddr *sa, socklen_t n) {
  (void)fd; (void)sa; (void)n;
  connections++;
  errno = EIO;
  return -1;
}

static int refuse_timeout;
int __real_setsockopt(int, int, int, const void *, socklen_t);
int __wrap_setsockopt(int fd, int level, int option, const void *value, socklen_t len) {
  if(refuse_timeout == option && level == SOL_SOCKET) {
    errno = EINVAL;
    return -1;
  }
  return __real_setsockopt(fd, level, option, value, len);
}

static void exit_before_accept(unsigned short port, void *arg) {
  (void)port; (void)arg;
  websrv_request_exit();
  /* Reuse a prematurely closed listener's slot before the loop can exit. */
  replacement = open("/dev/null", O_RDONLY);
  assert(replacement >= 0);
}

int __wrap_main(void) {
  fail_alloc = 1;
  bfpilot_autoload_start();
  int oom_ok = !fail_alloc && strstr(message, "Out of memory");
  refuse_timeout = SO_RCVTIMEO;
  int bounded = bfpilot_pkg_worker_stop() == -EINVAL && connections == 0;
  refuse_timeout = SO_SNDTIMEO;
  bounded = bounded && bfpilot_pkg_worker_stop() == -EINVAL && connections == 0;
  refuse_timeout = 0;
  printf("refused worker socket timeout prevents connection=%d\n", bounded);
  int ping_ok = bfpilot_pkg_worker_stop() == -EIO && connections == 1;
  int rc = websrv_listen(0, 0, exit_before_accept, NULL);
  int fd_ok = rc == 0 && fcntl(replacement, F_GETFD) >= 0;
  if(fd_ok) close(replacement);
  printf("autoload error initialized=%d, failed ping no STOP=%d, reused fd intact=%d\n",
         oom_ok, ping_ok, fd_ok);
  return !(oom_ok && bounded && ping_ok && fd_ok);
}
