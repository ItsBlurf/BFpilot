/* BFpilot (MIT). A long sequential write can progressively slow down on
 * PS5 exFAT. The idea of renewing the handle comes from Booskazed's
 * WFM PR #52. This implementation measures each transfer independently. */
#pragma once

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __PROSPERO__
#include <sys/mount.h>
#include <sys/syscall.h>
#endif

#define EXFAT_SAMPLE (32ULL << 20)

struct exfat_output {
  const char *path;
  uint64_t left, window;
  long since, best;
  unsigned slow;
  int checked;
};

static inline int exfat_usb_path(const char *path) {
  if(strncmp(path, "/mnt/usb", 8)) return 0;
  path += 8;
  if(*path < '0' || *path > '9') return 0;
  do { ++path; } while(*path >= '0' && *path <= '9');
  return *path == '/';
}

static inline void exfat_output_init(struct exfat_output *s, const char *path, uint64_t remaining) {
  *s = (struct exfat_output){0};
  if(remaining >= 4 * EXFAT_SAMPLE && exfat_usb_path(path)) {
    s->path = path;
    s->left = remaining;
    s->since = monotonic_ms();
  }
}

static inline int exfat_output_supported(int fd) {
#ifdef __PROSPERO__
  struct statfs info = {0};
  if(bfpilot_syscall(SYS_fstatfs, fd, (long)(uintptr_t)&info, 0, 0, 0)) {
    if(errno == EIO || errno == ESTALE || errno == EBADF || errno == EFAULT) return -1;
    return 0; /* Missing feature: keep the existing output open. */
  }
  return !memcmp(info.f_fstypename, "exfatfs", 8) || !memcmp(info.f_fstypename, "exfat", 6);
#else
  (void)fd;
  return 0;
#endif
}

/* Keep the original open until a new descriptor is proven to refer to
 * the same regular file and offset. Never truncate, create, or replay data.
 * Caller owns exactly one open descriptor even if this function fails. */
static inline int exfat_output_renew(struct exfat_output *s, int *out) {
  struct stat current, replacement;
  if(fstat(*out, &current) != 0) return -1;
  off_t position = lseek(*out, 0, SEEK_CUR);
  if(position < 0) return -1;
  if(!S_ISREG(current.st_mode) || current.st_size != position) {
    errno = ESTALE;
    return -1;
  }
  if(!current.st_ino || current.st_nlink != 1) {
    s->path = NULL;
    return 0;
  }
  int next = open(s->path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if(next < 0) {
    if(errno == EMFILE || errno == ENFILE || errno == EBUSY || errno == EACCES) {
      s->path = NULL;
      return 0;
    }
    return -1;
  }
  int error = 0;
  if(fstat(next, &replacement) != 0) error = errno;
  else if(!S_ISREG(replacement.st_mode) || replacement.st_dev != current.st_dev ||
          replacement.st_ino != current.st_ino || replacement.st_nlink != 1 ||
          replacement.st_size != position) error = ESTALE;
  else if(lseek(next, position, SEEK_SET) < 0) error = errno;
  if(error) {
    close(next);
    errno = error;
    return -1;
  }
  int previous = *out;
  *out = next;
  return close(previous);
}

/* A single stall, a slow source, or a uniformly slow disk should not cause
 * frequent reopens. Reset the baseline after each change. The sample
 * interval is intentionally much larger than a copy or upload buffer. */
static inline int exfat_output_advance(struct exfat_output *s, int *out, size_t written) {
  if(!s->path) return 0;
  if(written >= s->left || (s->left -= written) < EXFAT_SAMPLE) {
    s->path = NULL;
    return 0;
  }
  s->window += written;
  if(s->window < EXFAT_SAMPLE) return 0;
  long now = monotonic_ms();
  long elapsed = now - s->since;
  s->window = 0;
  s->since = now;
  if(elapsed <= 0) return 0;
  if(!s->best || elapsed < s->best) s->best = elapsed;
  if(elapsed < 250 || elapsed / 2 < s->best) {
    s->slow = 0;
    return 0;
  }
  if(++s->slow < 2) return 0;
  if(!s->checked) {
    int supported = exfat_output_supported(*out);
    if(supported < 0) return -1;
    if(!supported) {
      s->path = NULL;
      return 0;
    }
    s->checked = 1;
  }
  s->best = 0;
  s->slow = 0;
  if(exfat_output_renew(s, out)) return -1;
  s->since = monotonic_ms();
  return 0;
}
