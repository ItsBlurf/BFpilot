/* Runs the production worker and client against a fake AppInst on the host:
 * one package that never returns must not block the packages after it.
 *
 * Linux: scripts/test_pkg_worker_recovery.sh */
#include <assert.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/wait.h>
#include "../src/pkg_worker_client.c"

static const char *worker_binary;
static int launches;

void bfpilot_log(const char *format, ...) { (void)format; }
int bfpilot_smb_path(const char *path) { (void)path; return 0; }
int bfpilot_pkg_remote_stamp(const char *p, bfpilot_pkg_source_stamp_t *s, bfpilot_pkg_file_info_t *i) { (void)p;(void)s;(void)i; return -EIO; }
int bfpilot_pkg_source_register(const char *p, const bfpilot_pkg_source_stamp_t *s, char *o, size_t n) { (void)p;(void)s;(void)o;(void)n; return -EIO; }
int bfpilot_pkg_source_drop(const char *uri) { (void)uri; return 0; }
size_t bfpilot_utf8_sequence_length(const unsigned char *t) { (void)t; return 1; }
int bfpilot_pkg_file_is_system(const bfpilot_pkg_file_info_t *i) { (void)i; return 0; }
int bfpilot_pkg_file_validate(const char *p, bfpilot_pkg_file_info_t *i, char *e, size_t n) {
  (void)p;(void)e;(void)n; memset(i, 0, sizeof(*i)); return 0;
}
int bfpilot_launch_payload_memory(const void *d, size_t n, const char *l) {
  (void)d;(void)n;(void)l;
  launches++;
  pid_t pid = fork();
  if(pid == 0) { execl(worker_binary, worker_binary, (char *)NULL); _exit(127); }
  return pid > 0 ? 0 : -errno;
}

static int
install(const char *path, long *seconds) {
  bfpilot_appinst_result_t result;
  time_t start = monotonic_seconds();
  int rc = bfpilot_appinst_install_pkg(path, "", &result);
  *seconds = (long)(monotonic_seconds() - start);
  printf("%-18s rc=%d after %lds, worker starts=%d\n", path, rc, *seconds, launches);
  return rc;
}

int main(int argc, char **argv) {
  assert(argc == 2);
  signal(SIGCHLD, SIG_IGN);
  worker_binary = argv[1];
  long seconds;
  assert(install("/data/ok-1.pkg", &seconds) == 0 && launches == 1);
  assert(install("/data/ok-2.pkg", &seconds) == 0 && launches == 1);
  assert(install("/data/reject.pkg", &seconds) < 0 && launches == 1);
  /* longer than the install limit, but done within the grace time */
  assert(install("/data/slow.pkg", &seconds) == -EBUSY);
  assert(install("/data/ok-3.pkg", &seconds) == 0 && launches == 1);
  /* never returns: the next package gets a fresh worker */
  assert(install("/data/hang.pkg", &seconds) == -EBUSY && seconds <= 4);
  assert(install("/data/ok-4.pkg", &seconds) == 0 && launches == 2 && seconds <= 8);
  assert(install("/data/ok-5.pkg", &seconds) == 0 && launches == 2);
  /* shutdown works while a package hangs */
  assert(install("/data/hang.pkg", &seconds) == -EBUSY);
  assert(bfpilot_pkg_worker_stop() == 0);
  usleep(300000);
  bfpilot_appinst_result_t result;
  assert(worker_is_absent(worker_ping(&result)));
  puts("pkg worker recovery checks passed");
  return 0;
}
