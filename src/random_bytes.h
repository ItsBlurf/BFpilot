#ifndef BFPILOT_RANDOM_BYTES_H
#define BFPILOT_RANDOM_BYTES_H

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static inline int bfpilot_random_bytes(void *data, size_t size) {
  /* The console may expose the kernel random device through a device alias. */
  int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return -errno;
  struct stat device;
  int rc = fstat(fd, &device) ? -errno : 0;
  if (!rc && !S_ISCHR(device.st_mode))
    rc = -ENODEV;
  unsigned char *cursor = data;
  while (!rc && size) {
    ssize_t got = read(fd, cursor, size);
    if (got < 0 && errno == EINTR)
      continue;
    if (got <= 0) {
      rc = got < 0 ? -errno : -EIO;
      break;
    }
    cursor += got;
    size -= (size_t)got;
  }
  if (close(fd) && !rc)
    rc = -errno;
  return rc;
}

#endif
