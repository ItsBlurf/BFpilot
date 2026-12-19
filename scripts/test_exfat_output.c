/* Isolated host test: cc -std=gnu11 -Isrc scripts/test_exfat_output.c -o test */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static long tick;
static long monotonic_ms(void) { return tick; }
#include "exfat_output.h"

static int advance(struct exfat_output *s, int *fd, long duration) {
  tick += duration;
  return exfat_output_advance(s, fd, EXFAT_SAMPLE);
}

int main(void) {
  struct exfat_output state;
  assert(!exfat_usb_path("/mnt/usb/abc"));
  assert(!exfat_usb_path("/mnt/usb3-old/file"));
  assert(!exfat_usb_path("/mnt/ext0/stage"));
  assert(exfat_usb_path("/mnt/usb10/stage"));
  exfat_output_init(&state, "/mnt/usb0/new", EXFAT_SAMPLE);
  assert(!state.path);
  exfat_output_init(&state, "/data/new", 1ULL << 35);
  assert(!state.path);

  char tmp[] = "/tmp/bfpilot-output-XXXXXX";
  assert(mkdtemp(tmp) && !chdir(tmp));
  int fd = open("part", O_WRONLY | O_CREAT | O_EXCL, 0600);
  assert(fd >= 0);
  int first = fd;
  /* Preserve a resumed prefix and an offset past 4 GiB with a sparse file. */
  off_t prefix = (1ULL << 32) + 17;
  assert(lseek(fd, prefix, SEEK_SET) == prefix && write(fd, "a", 1) == 1);
  exfat_output_init(&state, "/mnt/usb1/new", 8 * EXFAT_SAMPLE);
  assert(!advance(&state, &fd, 100));
  assert(!advance(&state, &fd, 300));
  assert(!advance(&state, &fd, 400));
  assert(!state.path && fd == first); /* non-exFAT, skip */

  exfat_output_init(&state, "/mnt/usb1/new", 8 * EXFAT_SAMPLE);
  state.checked = 1; /* simulate a positive descriptor-based exFAT check */
  state.path = "part";
  assert(!advance(&state, &fd, 110));
  assert(!advance(&state, &fd, 350));
  assert(!advance(&state, &fd, 125)); /* isolated stall */
  assert(!advance(&state, &fd, 400) && fd == first);
  assert(!advance(&state, &fd, 400) && fd != first);
  assert(fcntl(first, F_GETFD) == -1 && errno == EBADF);
  assert(lseek(fd, 0, SEEK_CUR) == prefix + 1 && write(fd, "b", 1) == 1);
  char result[2];
  int check = open("part", O_RDONLY);
  assert(check >= 0 && pread(check, result, 2, prefix) == 2 && !memcmp(result, "ab", 2));
  assert(!close(check));

  /* Substituted names (including identical sizes) must stop the transfer. */
  assert(!rename("part", "retained"));
  int other = open("part", O_WRONLY | O_CREAT | O_EXCL, 0600);
  assert(other >= 0 && !ftruncate(other, prefix + 2) && !close(other));
  int current = fd;
  assert(exfat_output_renew(&state, &fd) == -1 && errno == ESTALE && fd == current);
  assert(!unlink("part") && !symlink("retained", "part"));
  assert(exfat_output_renew(&state, &fd) == -1 && errno == ELOOP && fd == current);
  assert(!close(fd));
  assert(exfat_output_renew(&state, &fd) == -1 && errno == EBADF);
  assert(!unlink("part") && !unlink("retained") && !chdir("/") && !rmdir(tmp));
  puts("exFAT output checks passed");
}
