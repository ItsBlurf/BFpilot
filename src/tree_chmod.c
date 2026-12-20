#include "fs_at.h"
#include "tree_chmod.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHMOD_MAX_DEPTH 64U
#define CHMOD_MAX_DIRS 262144U

typedef struct { dev_t dev; ino_t ino; int used; } identity_t;
typedef struct { identity_t *slots; size_t count, capacity; } visited_t;

static size_t
identity_hash(dev_t dev, ino_t ino, size_t capacity) {
  uint64_t hash = (uint64_t)dev * UINT64_C(0x9e3779b97f4a7c15) ^
                  (uint64_t)ino * UINT64_C(0xbf58476d1ce4e5b9);
  return (size_t)hash & (capacity - 1);
}

static int
visit(visited_t *set, const struct stat *st) {
  if(!set->capacity || set->count * 2 >= set->capacity) {
    if(set->count >= CHMOD_MAX_DIRS) return -E2BIG;
    size_t capacity = set->capacity ? set->capacity * 2 : 128;
    identity_t *slots = calloc(capacity, sizeof(*slots));
    if(!slots) return -ENOMEM;
    for(size_t i = 0; i < set->capacity; i++) {
      if(!set->slots[i].used) continue;
      size_t pos = identity_hash(set->slots[i].dev, set->slots[i].ino, capacity);
      while(slots[pos].used) pos = (pos + 1) & (capacity - 1);
      slots[pos] = set->slots[i];
    }
    free(set->slots);
    set->slots = slots;
    set->capacity = capacity;
  }
  size_t pos = identity_hash(st->st_dev, st->st_ino, set->capacity);
  while(set->slots[pos].used) {
    if(set->slots[pos].dev == st->st_dev && set->slots[pos].ino == st->st_ino) return 0;
    pos = (pos + 1) & (set->capacity - 1);
  }
  set->slots[pos] = (identity_t){st->st_dev, st->st_ino, 1};
  set->count++;
  return 1;
}

static int
same_entry(const struct stat *a, const struct stat *b) {
  return a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
         (a->st_mode & S_IFMT) == (b->st_mode & S_IFMT);
}

/* A file owner can grant read access without already having it. Only use
 * the name relative to the pinned parent, never a following chmod(path). */
static int
grant_at(int parent, const char *name, const struct stat *expected, mode_t mode) {
  struct stat st;
  if(bfpilot_fs_fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW)) return -errno;
  if(!same_entry(expected, &st)) return -EAGAIN;
  if(bfpilot_fs_chmod_nofollow(parent, name, mode)) return -errno;
  if(bfpilot_fs_fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW)) return -errno;
  if(!same_entry(expected, &st)) return -EAGAIN;
  return (st.st_mode & 07777) == mode ? 0 : -ENOTSUP;
}

static int
set_mode(int fd, mode_t mode, bfpilot_chmod_result_t *result) {
  if(fchmod(fd, mode)) return -errno;
  if(result) {
    struct stat st;
    if(fstat(fd, &st)) return -errno;
    if((st.st_mode & 07777) != mode) return -ENOTSUP;
    result->verified++;
  }
  return 0;
}

/* For a locked directory, grant only the requested mode before descent.
 * All other directories are changed after their children. */
static int
open_entry(int parent, const char *name, const struct stat *expected, mode_t mode,
           int descend, bfpilot_chmod_result_t *result, int *out) {
  *out = -1;
  int directory = S_ISDIR(expected->st_mode);
  int flags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK | (directory ? O_DIRECTORY : 0);
  int grant = result && directory && descend && (mode & 0500) == 0500 &&
              (expected->st_mode & 0500) != 0500;
  if(grant) {
    int rc = grant_at(parent, name, expected, mode);
    if(rc) return rc;
  }
  int fd = bfpilot_fs_openat(parent, name, flags, 0);
  if(fd < 0) {
    if(errno != EACCES || !result || (directory && descend)) return -errno;
    int rc = grant_at(parent, name, expected, mode);
    if(!rc) result->verified++;
    return rc;
  }
  struct stat st;
  int rc = fstat(fd, &st) ? -errno : same_entry(expected, &st) ? 0 : -EAGAIN;
  if(rc) close(fd);
  else *out = fd;
  return rc;
}

static int
walk_chmod(int fd, const struct stat *root, mode_t mode,
            int (*cancelled)(void *), void *context, int sync_files,
            bfpilot_tree_totals_t *totals, bfpilot_chmod_result_t *result) {
  DIR *first = fdopendir(fd);
  if(!first) { int error = errno; close(fd); return -error; }
  /* Heap frames avoid both unbounded recursion and path-sized stack frames. */
  DIR **frames = calloc(CHMOD_MAX_DEPTH + 1, sizeof(*frames));
  if(!frames) { closedir(first); return -ENOMEM; }
  visited_t visited = {0};
  int rc = visit(&visited, root);
  if(rc < 0) { closedir(first); free(frames); free(visited.slots); return rc; }
  size_t depth = 0;
  frames[0] = first;
  rc = 0;
  for(;;) {
    if(cancelled && cancelled(context)) { rc = -ECANCELED; break; }
    DIR *dir = frames[depth];
    errno = 0;
    struct dirent *entry = readdir(dir);
    if(!entry) {
      if(errno) { rc = -errno; break; }
      /* Post-order preserves access when removing directory search bits. */
      rc = set_mode(dirfd(dir), mode, result);
      if(rc) break;
      frames[depth] = NULL;
      if(closedir(dir) != 0) { rc = -errno; break; }
      if(depth == 0) break;
      depth--;
      continue;
    }
    if(!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
    struct stat child;
    if(bfpilot_fs_fstatat(dirfd(dir), entry->d_name, &child, AT_SYMLINK_NOFOLLOW) != 0) {
      rc = -errno; break;
    }
    if(S_ISLNK(child.st_mode)) { if(result) result->skipped++; continue; }
    if(child.st_dev != root->st_dev) { rc = -EXDEV; break; }
    if(!S_ISDIR(child.st_mode) && !S_ISREG(child.st_mode)) { rc = -ENOTSUP; break; }
    if(S_ISDIR(child.st_mode) && depth == CHMOD_MAX_DEPTH) { rc = -ELOOP; break; }
    rc = open_entry(dirfd(dir), entry->d_name, &child, mode, 1, result, &fd);
    if(rc) break;
    if(fd < 0) continue; /* grant_at already verified an unreadable file */
    if(S_ISDIR(child.st_mode)) {
      int fresh = visit(&visited, &child);
      if(fresh <= 0) {
        close(fd);
        if(fresh < 0 || result) { rc = fresh < 0 ? fresh : -ELOOP; break; }
        continue;
      }
      DIR *next = fdopendir(fd);
      if(!next) { rc = -errno; close(fd); break; }
      frames[++depth] = next;
    } else {
      rc = set_mode(fd, mode, result);
      if(rc == 0 && sync_files && fsync(fd) != 0) rc = -errno;
      if(rc == 0 && totals) {
        unsigned long long bytes = child.st_size > 0 ? (unsigned long long)child.st_size : 0;
        if(totals->files == ULLONG_MAX || bytes > ULLONG_MAX - totals->bytes)
          rc = -EOVERFLOW;
        else { totals->files++; totals->bytes += bytes; }
      }
      if(close(fd) != 0 && rc == 0) rc = -errno;
      if(rc != 0) break;
    }
  }
  for(size_t i = 0; i <= CHMOD_MAX_DEPTH; i++) {
    if(frames[i] && closedir(frames[i]) != 0 && rc == 0) rc = -errno;
  }
  free(frames);
  free(visited.slots);
  return rc;
}

/* Pin every parent component. The selected root defines the device
 * boundary. No path truncation, dot components or traversal through links. */
static int
change_path(const char *path, mode_t mode, int recursive, int require_dir,
            int (*cancelled)(void *), void *context, bfpilot_chmod_result_t *result) {
  if(!path || *path != '/' || !result) return -EINVAL;
  memset(result, 0, sizeof(*result));
  if(cancelled && cancelled(context)) return -ECANCELED;
  char copy[1024];
  if(strlen(path) >= sizeof(copy)) return -ENAMETOOLONG;
  strcpy(copy, path);
  char *save = NULL, *name = strtok_r(copy, "/", &save);
  if(!name) return -EINVAL;
  int parent = open("/", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if(parent < 0) return -errno;
  int fd = -1, rc = 0;
  struct stat root;
  for(;;) {
    if(!strcmp(name, ".") || !strcmp(name, "..")) { rc = -EINVAL; break; }
    char *next = strtok_r(NULL, "/", &save);
    if(!next) {
      if(bfpilot_fs_fstatat(parent, name, &root, AT_SYMLINK_NOFOLLOW)) rc = -errno;
      else if(require_dir && !S_ISDIR(root.st_mode)) rc = -ENOTDIR;
      else if(!S_ISDIR(root.st_mode) && !S_ISREG(root.st_mode)) rc = -ENOTSUP;
      else rc = open_entry(parent, name, &root, mode, recursive, result, &fd);
      break;
    }
    int sub = bfpilot_fs_openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW, 0);
    if(sub < 0) { rc = -errno; break; }
    if(close(parent)) { rc = -errno; close(sub); return rc; }
    parent = sub;
    name = next;
  }
  if(close(parent) && !rc) rc = -errno;
  if(fd < 0) return rc;
  if(!rc && recursive && S_ISDIR(root.st_mode))
    return walk_chmod(fd, &root, mode, cancelled, context, 0, NULL, result);
  if(!rc) rc = set_mode(fd, mode, result);
  if(close(fd) && !rc) rc = -errno;
  return rc;
}

int bfpilot_chmod_checked(const char *path, mode_t mode, int recursive,
    int (*cancelled)(void *), void *context, bfpilot_chmod_result_t *result) {
  return change_path(path, mode, recursive, 0, cancelled, context, result);
}

int bfpilot_tree_chmod(const char *path, mode_t mode,
                       int (*cancelled)(void *), void *context) {
  bfpilot_chmod_result_t result;
  return change_path(path, mode, 1, 1, cancelled, context, &result);
}

int bfpilot_tree_finalize(const char *path, mode_t mode,
                          int (*cancelled)(void *), void *context) {
  return bfpilot_tree_finalize_stats(path, mode, cancelled, context, NULL);
}
int bfpilot_tree_finalize_stats(const char *path, mode_t mode,
    int (*cancelled)(void *), void *context, bfpilot_tree_totals_t *totals) {
  if(totals) memset(totals, 0, sizeof(*totals));
  if(!path || !*path) return -EINVAL;
  struct stat root, opened;
  if(lstat(path, &root)) return -errno;
  if(!S_ISDIR(root.st_mode)) return -ENOTDIR;
  int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if(fd < 0) return -errno;
  int rc = fstat(fd, &opened) ? -errno : same_entry(&root, &opened) ? 0 : -EAGAIN;
  if(rc) { close(fd); return rc; }
  return walk_chmod(fd, &root, mode, cancelled, context, 1, totals, NULL);
}
