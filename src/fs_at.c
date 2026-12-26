#include "fs_at.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#ifdef __PROSPERO__
#include <sys/syscall.h>
/* The installed SDK libc's at-syscall fallbacks return directly after syscall,
 * leaving a positive errno in RAX on carry. That value is indistinguishable
 * from a valid fd for openat. Capture carry at the syscall boundary instead of
 * interpreting a positive result or a stale thread errno afterwards. */
long bfpilot_syscall(long number, long a, long b, long c, long d, long e) {
  register long fourth __asm__("r10") = d;
  register long fifth __asm__("r8") = e;
  long result;
  unsigned char failed;
  __asm__ volatile("syscall; setc %1"
      : "=a"(result), "=qm"(failed)
      : "a"(number), "D"(a), "S"(b), "d"(c), "r"(fourth), "r"(fifth)
      : "rcx", "r11", "memory", "cc");
  if(failed) { errno = (int)result; return -1; }
  return result;
}
#endif
int bfpilot_fs_openat(int dir, const char *path, int flags, mode_t mode) {
#ifdef __PROSPERO__
  return (int)bfpilot_syscall(SYS_openat, dir, (long)(uintptr_t)path, flags, mode, 0);
#else
  return openat(dir, path, flags, mode);
#endif
}
int bfpilot_fs_chmod_nofollow(int dir, const char *path, mode_t mode) {
#ifdef __PROSPERO__
  return (int)bfpilot_syscall(SYS_fchmodat, dir, (long)(uintptr_t)path, mode, AT_SYMLINK_NOFOLLOW, 0);
#else
  return fchmodat(dir, path, mode, AT_SYMLINK_NOFOLLOW);
#endif
}
int bfpilot_fs_mkdirat(int dir, const char *path, mode_t mode) {
#ifdef __PROSPERO__
  return (int)bfpilot_syscall(SYS_mkdirat, dir, (long)(uintptr_t)path, mode, 0, 0);
#else
  return mkdirat(dir, path, mode);
#endif
}
int bfpilot_fs_fstatat(int dir, const char *path, struct stat *st, int flags) {
#ifdef __PROSPERO__
  return (int)bfpilot_syscall(SYS_fstatat, dir, (long)(uintptr_t)path, (long)(uintptr_t)st, flags, 0);
#else
  return fstatat(dir, path, st, flags);
#endif
}
int bfpilot_fs_unlinkat(int dir, const char *path, int flags) {
#ifdef __PROSPERO__
  return (int)bfpilot_syscall(SYS_unlinkat, dir, (long)(uintptr_t)path, flags, 0, 0);
#else
  return unlinkat(dir, path, flags);
#endif
}
int bfpilot_fs_renameat(int old_dir, const char *old_path,
                       int new_dir, const char *new_path) {
#ifdef __PROSPERO__
  return (int)bfpilot_syscall(SYS_renameat, old_dir, (long)(uintptr_t)old_path,
                       new_dir, (long)(uintptr_t)new_path, 0);
#else
  return renameat(old_dir, old_path, new_dir, new_path);
#endif
}
ssize_t bfpilot_fs_readlinkat(int dir, const char *path, char *buf, size_t size) {
#ifdef __PROSPERO__
  return (ssize_t)bfpilot_syscall(SYS_readlinkat, dir, (long)(uintptr_t)path,
                           (long)(uintptr_t)buf, (long)size, 0);
#else
  return readlinkat(dir, path, buf, size);
#endif
}
int bfpilot_fs_symlinkat(const char *target, int dir, const char *path) {
#ifdef __PROSPERO__
  return (int)bfpilot_syscall(SYS_symlinkat, (long)(uintptr_t)target, dir,
                        (long)(uintptr_t)path, 0, 0);
#else
  return symlinkat(target, dir, path);
#endif
}
int bfpilot_fs_linkat(int old_dir, const char *old_path,
                     int new_dir, const char *new_path, int flags) {
#ifdef __PROSPERO__
  return (int)bfpilot_syscall(SYS_linkat, old_dir, (long)(uintptr_t)old_path,
                       new_dir, (long)(uintptr_t)new_path, flags);
#else
  return linkat(old_dir, old_path, new_dir, new_path, flags);
#endif
}
int bfpilot_fs_dup(int fd) {
#ifdef __PROSPERO__
  return (int)bfpilot_syscall(SYS_dup, fd, 0, 0, 0, 0);
#else
  return dup(fd);
#endif
}
int bfpilot_fs_futimens(int fd, const struct timespec times[2]) {
#ifdef __PROSPERO__
  return (int)bfpilot_syscall(SYS_futimens, fd, (long)(uintptr_t)times, 0, 0, 0);
#else
  return futimens(fd, times);
#endif
}

static int same_directory(int dir, const char *name, const struct stat *expected) {
  struct stat st;
  if (bfpilot_fs_fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW)) return -errno;
  return S_ISDIR(st.st_mode) && st.st_dev == expected->st_dev &&
         st.st_ino == expected->st_ino && st.st_uid == expected->st_uid &&
         st.st_mode == expected->st_mode ? 0 : -EAGAIN;
}

/* Never make exposed data trusted by changing its mode. Move the
   whole directory into a new private container and leave its bytes alone.
   If interrupted after the rename, normal startup creates an empty store. */
int bfpilot_fs_isolate_store(const char *parent, const char *leaf, char *saved, size_t capacity) {
  if (!parent || !saved || !capacity || !leaf || !*leaf || strchr(leaf, '/') ||
      !strcmp(leaf, ".") || !strcmp(leaf, "..")) return -EINVAL;
  int dir = open(parent, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if (dir < 0) return -errno;
  struct stat base, old, holder, fresh;
  int rc = 0, box = -1, next = -1;
  if (fstat(dir, &base) || bfpilot_fs_fstatat(dir, leaf, &old, AT_SYMLINK_NOFOLLOW)) {
    rc = -errno; goto done;
  }
  if (!S_ISDIR(old.st_mode) || !(old.st_mode & 077) || old.st_dev != base.st_dev ||
      old.st_uid != geteuid() || base.st_uid != geteuid()) {
    rc = -EACCES; goto done;
  }
  for (unsigned i = 0; i < 32; i++) {
    int n = snprintf(saved, capacity, "%s-held-%ld-%u", leaf, (long)getpid(), i);
    if (n < 0 || (size_t)n >= capacity) { rc = -ENAMETOOLONG; goto done; }
    if (!bfpilot_fs_mkdirat(dir, saved, 0700)) break;
    if (errno != EEXIST || i == 31) { rc = -errno; goto done; }
  }
  box = bfpilot_fs_openat(dir, saved, O_RDONLY | O_DIRECTORY | O_NOFOLLOW, 0);
  if (box < 0 || fstat(box, &holder)) { rc = -errno; goto done; }
  if (holder.st_dev != base.st_dev || holder.st_uid != geteuid() ||
      (holder.st_mode & 0777) != 0700) { rc = -EACCES; goto done; }
  rc = same_directory(dir, saved, &holder);
  if (!rc) rc = same_directory(dir, leaf, &old);
  if (rc) goto done;
  if (bfpilot_fs_renameat(dir, leaf, box, leaf)) { rc = -errno; goto done; }
  rc = same_directory(box, leaf, &old);
  if (rc) goto done;
  if (bfpilot_fs_mkdirat(dir, leaf, 0700)) { rc = -errno; goto done; }
  next = bfpilot_fs_openat(dir, leaf, O_RDONLY | O_DIRECTORY | O_NOFOLLOW, 0);
  if (next < 0 || fstat(next, &fresh)) { rc = -errno; goto done; }
  if (fresh.st_dev != base.st_dev || fresh.st_uid != geteuid() ||
      (fresh.st_mode & 0777) != 0700 || fresh.st_ino == old.st_ino) rc = -EACCES;
  if (!rc) rc = same_directory(dir, leaf, &fresh);
done:
  if (box >= 0 && close(box) && !rc) rc = -errno;
  if (close(dir) && !rc) rc = -errno;
  if (rc && next >= 0) close(next);
  return rc ? rc : next;
}
