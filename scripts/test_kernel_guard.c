/* Host test: kernel pipe release against a model of FreeBSD 11's rules for
   IPV6_PKTINFO and pipe close. Link with -Wl,--wrap=setsockopt. */
#include "../src/kernel_guard.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

#define PIPE_KADDR 0xffff80001234a000UL
#define MASTER 7
#define VICTIM 8

static unsigned char k_pipe[96];
static uint64_t k_pktinfo;      /* the victim's option pointer */
static int k_option_freed, k_calls, k_fail_call, failures;

#define CHECK(x) do { if(!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while(0)

int
__wrap_setsockopt(int fd, int level, int name, const void *value, socklen_t size) {
  static const unsigned char zero[16];
  uint32_t ifindex;
  k_calls++;
  if(k_calls == k_fail_call) { errno = ENOBUFS; return -1; }
  if(level != IPPROTO_IPV6 || name != 46 || size != 20) { errno = EINVAL; return -1; }
  memcpy(&ifindex, (const char *)value + 16, 4);
  if(!ifindex && !memcmp(value, zero, 16)) { k_option_freed = 1; return 0; }
  if(*(const unsigned char *)value == 0xff) { errno = EINVAL; return -1; }
  if(ifindex) { errno = ENXIO; return -1; }
  if(fd == MASTER) { memcpy(&k_pktinfo, value, 8); return 0; }
  if(fd != VICTIM || k_pktinfo < PIPE_KADDR ||
     k_pktinfo + 20 > PIPE_KADDR + sizeof(k_pipe)) { errno = EFAULT; return -1; }
  memcpy(k_pipe + (k_pktinfo - PIPE_KADDR), value, 20);
  return 0;
}

/* pipe_free_kmem(): bytes of the shared pipe map released on close. */
static uint64_t
close_would_unmap(void) {
  uint64_t buffer; uint32_t size;
  memcpy(&buffer, k_pipe + 16, 8); memcpy(&size, k_pipe + 12, 4);
  return buffer ? size : 0;
}

static void
sdk_left_state(uint64_t kaddr) {
  uint32_t words[4] = {0x40000000, 0x40000000, 8, 0x40000000};
  memset(k_pipe, 0xa5, sizeof(k_pipe));
  memcpy(k_pipe, words, 16); memcpy(k_pipe + 16, &kaddr, 8);
  k_pktinfo = 0; k_option_freed = k_calls = k_fail_call = 0;
}

/* Crash handler: waits for the thread using the pipe, then blocks new use. */
static atomic_int order;

static void *
kernel_user(void *arg) {
  (void)arg;
  bfpilot_kernel_begin();
  atomic_store(&order, 1);
  usleep(300 * 1000);
  atomic_store(&order, 2);
  bfpilot_kernel_end();
  return NULL;
}

static void *
late_user(void *arg) {
  (void)arg;
  bfpilot_kernel_begin();
  atomic_store(&order, 9);  /* must never run */
  bfpilot_kernel_end();
  return NULL;
}

static void
crash_cases(void) {
  pthread_t user, late;
  pthread_create(&user, NULL, kernel_user, NULL);
  while(!atomic_load(&order)) usleep(1000);
  CHECK(bfpilot_kernel_crash_release() == 0);
  CHECK(atomic_load(&order) == 2);
  pthread_join(user, NULL);
  pthread_create(&late, NULL, late_user, NULL);
  usleep(200 * 1000);
  CHECK(atomic_load(&order) == 2);
  CHECK(bfpilot_kernel_crash_release() == 0);
}

int
main(void) {
  const uint64_t last[] = {0xffffffff8a3c00ffUL, 0xffff900000000000UL, 0xffffffffffffffffUL};
  for(unsigned i = 0; i < sizeof(last) / sizeof(*last); i++) {
    sdk_left_state(last[i]);
    CHECK(close_would_unmap() == 0x40000000);   /* the hazard exists */
    CHECK(bfpilot_kernel_pipe_release(MASTER, VICTIM, PIPE_KADDR) == 0);
    CHECK(close_would_unmap() == 0);
    CHECK(!k_option_freed && k_calls == 2);
    for(unsigned b = 24; b < sizeof(k_pipe); b++) CHECK(k_pipe[b] == 0xa5);
    /* Repeating it, as every start and exit path may, changes nothing. */
    CHECK(bfpilot_kernel_pipe_release(MASTER, VICTIM, PIPE_KADDR) == 0);
    CHECK(close_would_unmap() == 0 && !k_option_freed);
  }
  for(int call = 1; call <= 2; call++) {
    sdk_left_state(last[0]); k_fail_call = call;
    CHECK(bfpilot_kernel_pipe_release(MASTER, VICTIM, PIPE_KADDR) == -ENOBUFS);
    CHECK(k_calls == call && close_would_unmap() == 0x40000000);
  }
  sdk_left_state(last[0]);
  CHECK(bfpilot_kernel_pipe_release(-1, VICTIM, PIPE_KADDR) == -EINVAL);
  CHECK(bfpilot_kernel_pipe_release(MASTER, -1, PIPE_KADDR) == -EINVAL);
  CHECK(bfpilot_kernel_pipe_release(MASTER, VICTIM, 0) == -EINVAL);
  CHECK(bfpilot_kernel_pipe_release(MASTER, VICTIM, 0x00007fff12340000UL) == -EINVAL);
  CHECK(bfpilot_kernel_pipe_release(MASTER, VICTIM, PIPE_KADDR + 3) == -EINVAL);
  CHECK(k_calls == 0);
  crash_cases();
  printf("kernel guard failures=%d\n", failures);
  return failures != 0;
}
