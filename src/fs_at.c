#include "fs_at.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#ifdef __PROSPERO__
#include <sys/syscall.h>
/* The installed SDK libc's at-syscall fallbacks return directly after syscall,
 * leaving a positive errno in RAX on carry. That value is indistinguishable
 * from a valid fd for openat. Capture carry at the syscall boundary instead of
 * interpreting a positive result or a stale thread errno afterwards. */
static long syscall_at(long number, long a, long b, long c, long d, long e) {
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
  return (int)syscall_at(SYS_openat, dir, (long)(uintptr_t)path, flags, mode, 0);
#else
  return openat(dir, path, flags, mode);
#endif
}
int bfpilot_fs_chmod_nofollow(int dir, const char *path, mode_t mode) {
#ifdef __PROSPERO__
  return (int)syscall_at(SYS_fchmodat, dir, (long)(uintptr_t)path, mode, AT_SYMLINK_NOFOLLOW, 0);
#else
  return fchmodat(dir, path, mode, AT_SYMLINK_NOFOLLOW);
#endif
}
int bfpilot_fs_mkdirat(int dir, const char *path, mode_t mode) {
#ifdef __PROSPERO__
  return (int)syscall_at(SYS_mkdirat, dir, (long)(uintptr_t)path, mode, 0, 0);
#else
  return mkdirat(dir, path, mode);
#endif
}
int bfpilot_fs_fstatat(int dir, const char *path, struct stat *st, int flags) {
#ifdef __PROSPERO__
  return (int)syscall_at(SYS_fstatat, dir, (long)(uintptr_t)path, (long)(uintptr_t)st, flags, 0);
#else
  return fstatat(dir, path, st, flags);
#endif
}
int bfpilot_fs_unlinkat(int dir, const char *path, int flags) {
#ifdef __PROSPERO__
  return (int)syscall_at(SYS_unlinkat, dir, (long)(uintptr_t)path, flags, 0, 0);
#else
  return unlinkat(dir, path, flags);
#endif
}
int bfpilot_fs_renameat(int old_dir, const char *old_path,
                       int new_dir, const char *new_path) {
#ifdef __PROSPERO__
  return (int)syscall_at(SYS_renameat, old_dir, (long)(uintptr_t)old_path,
                       new_dir, (long)(uintptr_t)new_path, 0);
#else
  return renameat(old_dir, old_path, new_dir, new_path);
#endif
}
ssize_t bfpilot_fs_readlinkat(int dir, const char *path, char *buf, size_t size) {
#ifdef __PROSPERO__
  return (ssize_t)syscall_at(SYS_readlinkat, dir, (long)(uintptr_t)path,
                           (long)(uintptr_t)buf, (long)size, 0);
#else
  return readlinkat(dir, path, buf, size);
#endif
}
int bfpilot_fs_symlinkat(const char *target, int dir, const char *path) {
#ifdef __PROSPERO__
  return (int)syscall_at(SYS_symlinkat, (long)(uintptr_t)target, dir,
                        (long)(uintptr_t)path, 0, 0);
#else
  return symlinkat(target, dir, path);
#endif
}
int bfpilot_fs_linkat(int old_dir, const char *old_path,
                     int new_dir, const char *new_path, int flags) {
#ifdef __PROSPERO__
  return (int)syscall_at(SYS_linkat, old_dir, (long)(uintptr_t)old_path,
                       new_dir, (long)(uintptr_t)new_path, flags);
#else
  return linkat(old_dir, old_path, new_dir, new_path, flags);
#endif
}
