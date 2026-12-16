#ifndef BFPILOT_FS_ERRORS_H
#define BFPILOT_FS_ERRORS_H

#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

/* End the whole scan on these errors, even when other roots remain. */
static inline int bfpilot_fs_fatal(int err) {
  return err == EIO || err == ESTALE || err == EBADF || err == EFAULT;
}

/* Check the opened folder, even if its name changed since the lookup. */
static inline DIR *bfpilot_open_dir(const char *path, const dev_t *device) {
  int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if(fd < 0) return NULL;
  if(device) {
    struct stat st;
    int rc = fstat(fd, &st);
    if(rc || st.st_dev != *device) {
      int error = rc ? errno : EXDEV;
      close(fd);
      errno = error;
      return NULL;
    }
  }
  DIR *dir = fdopendir(fd);
  if(!dir) { int error = errno; close(fd); errno = error; }
  return dir;
}

#endif
