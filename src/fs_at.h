#ifndef BFPILOT_FS_AT_H
#define BFPILOT_FS_AT_H
#include <sys/types.h>
#include <sys/stat.h>
#ifdef __cplusplus
extern "C" {
#endif
/* POSIX error semantics, including SDK fallbacks that expose raw errno in RAX. */
/* Retain an exposed internal directory. Return a fresh private fd or -errno. */
int bfpilot_fs_isolate_store(const char *parent, const char *leaf, char *saved, size_t capacity);
int bfpilot_fs_openat(int dir, const char *path, int flags, mode_t mode);
int bfpilot_fs_chmod_nofollow(int dir, const char *path, mode_t mode);
int bfpilot_fs_mkdirat(int dir, const char *path, mode_t mode);
int bfpilot_fs_fstatat(int dir, const char *path, struct stat *st, int flags);
int bfpilot_fs_unlinkat(int dir, const char *path, int flags);
int bfpilot_fs_renameat(int old_dir, const char *old_path,
                       int new_dir, const char *new_path);
int bfpilot_fs_linkat(int old_dir, const char *old_path,
                     int new_dir, const char *new_path, int flags);
ssize_t bfpilot_fs_readlinkat(int dir, const char *path, char *buf, size_t size);
int bfpilot_fs_symlinkat(const char *target, int dir, const char *path);
int bfpilot_fs_dup(int fd);
#ifdef __PROSPERO__
/* A system call that returns -1 and sets errno when it fails. */
long bfpilot_syscall(long number, long a, long b, long c, long d, long e);
#endif
int bfpilot_fs_futimens(int fd, const struct timespec times[2]);
#ifdef __cplusplus
}
#endif
#endif
