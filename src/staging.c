#include "fs_at.h"
#include "staging.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <dirent.h>
#include <signal.h>
#include <unistd.h>
#ifndef BFPILOT_STAGE_TRACE
#define BFPILOT_STAGE_TRACE(...) ((void)0)
#endif

static atomic_uint stage_sequence;

static int contains(const char *parent, const char *path) {
  size_t n = strlen(parent);
  return !strcmp(parent, "/") ||
      (!strncmp(parent, path, n) && (!path[n] || path[n] == '/'));
}

static int volume_matches(const char *path, dev_t device) {
  struct stat st;
  if(stat(path, &st) == 0) return st.st_dev == device;
  if(errno == EIO || errno == ESTALE || errno == EBADF || errno == EFAULT)
    return -1;
  return 0;
}

int bfpilot_drive_missing(const char *path) {
  char root[16] = "";
  size_t used = 0;
  for(int part = 0; part < 2; part++) {
    while(*path == '/' || (path[0] == '.' && path[1] == '/')) path++;
    size_t n = strcspn(path, "/");
    if(n + 2 > sizeof(root) - used) return 0;
    root[used++] = '/';
    memcpy(root + used, path, n);
    root[used += n] = 0;
    path += n;
  }
  if((strncmp(root, "/mnt/usb", 8) && strncmp(root, "/mnt/ext", 8)) || !root[8] ||
     root[8 + strspn(root + 8, "0123456789")]) return 0;
  struct stat drive, hub;
  if(stat(root, &drive)) return errno == ENOENT;
  return stat("/mnt", &hub) == 0 && drive.st_dev == hub.st_dev;
}

static int copy_path(char *out, size_t size, const char *path) {
  int n = snprintf(out, size, "%s", path);
  if(n < 0 || (size_t)n >= size) { errno = ENAMETOOLONG; return -1; }
  return 0;
}

static int child_directory(int parent, const char *name, dev_t device) {
  int mkdir_rc = bfpilot_fs_mkdirat(parent, name, 0700);
  BFPILOT_STAGE_TRACE("mkdirat parent=%d name=%s rc=%d errno=%d\n",parent,name,mkdir_rc,errno);
  if(mkdir_rc != 0 && errno != EEXIST) return -1;
  int fd = bfpilot_fs_openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW, 0);
  BFPILOT_STAGE_TRACE("openat parent=%d name=%s fd=%d errno=%d\n",parent,name,fd,errno);
  if(fd < 0) return -1;
  struct stat st;
  int rc = fstat(fd, &st);
  BFPILOT_STAGE_TRACE("fstat child fd=%d rc=%d dev=%lu expected=%lu errno=%d\n",fd,rc,(unsigned long)st.st_dev,(unsigned long)device,errno);
  if(rc != 0 || st.st_dev != device) {
    int error = rc != 0 ? errno : EXDEV;
    close(fd); errno = error; return -1;
  }
  return fd;
}

static int stage_at(const char *root, const struct stat *destination,
                     const char *kind, const char *avoid, char *out, size_t size) {
  /* A nested game mount is not a suitable staging volume. Do not fall back to
   * putting partially written executables in a watched homebrew tree. */
  const char *homebrew = strstr(root, "/homebrew");
  if(homebrew && (!homebrew[9] || homebrew[9] == '/')) {
    errno = EXDEV; return -1;
  }
  char *canonical = realpath(root, NULL);
  BFPILOT_STAGE_TRACE("realpath root=%s canonical=%s errno=%d\n",root,canonical?canonical:"null",errno);
  if(!canonical) return -1;
  int application_base = !strcmp(root, "/data");
  char candidate[1024];
  int n = snprintf(candidate, sizeof(candidate), "%s%s%s", canonical,
      !strcmp(canonical, "/") ? "" : "/",
      application_base ? "BFpilot/staging" : ".bfpilot-staging");
  if(n < 0 || (size_t)n >= sizeof(candidate)) {
    free(canonical); errno = ENAMETOOLONG; return -1;
  }
  if(avoid && contains(avoid, candidate)) {
    /* Backing up BFpilot's own data must not copy its growing private stage. */
    application_base = 0;
    n = snprintf(candidate, sizeof(candidate), "%s%s.bfpilot-staging", canonical,
                 !strcmp(canonical, "/") ? "" : "/");
    if(n < 0 || (size_t)n >= sizeof(candidate) ||
       contains(avoid, candidate)) {
      free(canonical); errno = EINVAL; return -1;
    }
  }
  int fd = open(canonical, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  BFPILOT_STAGE_TRACE("open root=%s fd=%d errno=%d\n",canonical,fd,errno);
  free(canonical);
  if(fd < 0) return -1;
  struct stat st;
  int rc = fstat(fd, &st);
  BFPILOT_STAGE_TRACE("fstat root fd=%d rc=%d dev=%lu expected=%lu errno=%d\n",fd,rc,(unsigned long)st.st_dev,(unsigned long)destination->st_dev,errno);
  if(rc != 0 || st.st_dev != destination->st_dev) {
    int error = rc != 0 ? errno : EXDEV;
    close(fd); errno = error; return -1;
  }
  char base[1024];
  if(application_base) {
    int app = child_directory(fd, "BFpilot", destination->st_dev);
    int error = errno;
    close(fd);
    if(app < 0) { errno = error; return -1; }
    fd = child_directory(app, "staging", destination->st_dev);
    error = errno;
    close(app);
    if(fd < 0) { errno = error; return -1; }
    snprintf(base, sizeof(base), "/data/BFpilot/staging");
  } else {
    int next = child_directory(fd, ".bfpilot-staging", destination->st_dev);
    int error = errno;
    close(fd);
    if(next < 0) { errno = error; return -1; }
    fd = next;
    int n = snprintf(base, sizeof(base), "%s%s.bfpilot-staging", root,
                     !strcmp(root, "/") ? "" : "/");
    if(n < 0 || (size_t)n >= sizeof(base)) {
      close(fd); errno = ENAMETOOLONG; return -1;
    }
  }
  struct stat named;
  rc = fstat(fd, &st);
  if(rc == 0) rc = lstat(base, &named);
  BFPILOT_STAGE_TRACE("verify base=%s rc=%d opened=%lu/%lu named=%lu/%lu errno=%d\n",base,rc,(unsigned long)st.st_dev,(unsigned long)st.st_ino,(unsigned long)named.st_dev,(unsigned long)named.st_ino,errno);
  if(rc != 0 || !S_ISDIR(named.st_mode) || named.st_dev != st.st_dev ||
     named.st_ino != st.st_ino || named.st_dev != destination->st_dev) {
    int error = rc != 0 ? errno : EAGAIN;
    close(fd); errno = error; return -1;
  }
  if(close(fd) != 0) return -1;
  struct timespec now;
  if(clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -1;
  unsigned sequence = atomic_fetch_add(&stage_sequence, 1);
  n = snprintf(out, size, "%s/%s-%ld-%ld-%ld-%u", base, kind,
                   (long)getpid(), (long)now.tv_sec, (long)now.tv_nsec, sequence);
  if(n < 0 || (size_t)n >= size) { errno = ENAMETOOLONG; return -1; }
  return 0;
}

static int stage_select(const char *parent, const char *kind, const char *avoid,
                         char *out, size_t size) {
  if(!parent || parent[0] != '/' || !kind || !*kind || strlen(kind) > 16 || !out || !size) {
    errno = EINVAL; return -1;
  }
  for(const char *p = kind; *p; p++) {
    if((*p < 'a' || *p > 'z') && *p != '-') { errno = EINVAL; return -1; }
  }
  struct stat destination, volume;
  if(stat(parent, &destination) != 0) return -1;
  if(!S_ISDIR(destination.st_mode)) { errno = ENOTDIR; return -1; }
  int match = volume_matches("/data", destination.st_dev);
  if(match < 0) return -1;
  if(match)
    return stage_at("/data", &destination, kind, avoid, out, size);
  for(int i = 0; i < 8; i++) {
    char root[32];
    snprintf(root, sizeof(root), "/mnt/usb%d", i);
    match = volume_matches(root, destination.st_dev);
    if(match < 0) return -1;
    if(match)
      return stage_at(root, &destination, kind, avoid, out, size);
    snprintf(root, sizeof(root), "/mnt/ext%d", i);
    match = volume_matches(root, destination.st_dev);
    if(match < 0) return -1;
    if(match)
      return stage_at(root, &destination, kind, avoid, out, size);
  }
  /* Other writable filesystems retain support. Ascend by stat identity to the
   * volume root without enumerating it or crossing its filesystem boundary. */
  char *canonical = realpath(parent, NULL);
  if(!canonical) return -1;
  char root[1024], ancestor[1024];
  int rc = copy_path(root, sizeof(root), canonical);
  free(canonical);
  if(rc != 0) return -1;
  while(strcmp(root, "/")) {
    if(copy_path(ancestor, sizeof(ancestor), root) != 0) return -1;
    char *slash = strrchr(ancestor, '/');
    if(slash == ancestor) slash[1] = 0;
    else *slash = 0;
    if(stat(ancestor, &volume) != 0) return -1;
    if(volume.st_dev != destination.st_dev) break;
    if(copy_path(root, sizeof(root), ancestor) != 0) return -1;
  }
  return stage_at(root, &destination, kind, avoid, out, size);
}
int bfpilot_stage_path_avoiding(const char *parent, const char *kind,
                               const char *source, char *out, size_t size) {
  char *canonical = source ? realpath(source, NULL) : NULL;
  if(source && !canonical) return -1;
  int rc = stage_select(parent, kind, canonical, out, size);
  int error = errno;
  free(canonical);
  errno = error;
  return rc;
}
int bfpilot_stage_path(const char *parent, const char *kind, char *out, size_t size) {
  return bfpilot_stage_path_avoiding(parent, kind, NULL, out, size);
}

long bfpilot_stage_owner(const char *name, const char *kind) {
  size_t n = kind ? strlen(kind) : 0;
  if(!name || !n || strncmp(name, kind, n) || name[n] != '-') return -1;
  long pid, sec, nsec; unsigned seq; char tail;
  if(sscanf(name + n + 1, "%ld-%ld-%ld-%u%c", &pid, &sec, &nsec, &seq, &tail) != 4 ||
     pid <= 0 || pid > INT_MAX) return -1;
  char again[96];
  int w = snprintf(again, sizeof(again), "%s-%ld-%ld-%ld-%u", kind, pid, sec, nsec, seq);
  return w > 0 && (size_t)w < sizeof(again) && !strcmp(again, name) ? pid : -1;
}
int bfpilot_stage_process_alive(long pid) {
  return kill((pid_t)pid, 0) == 0 || errno != ESRCH;
}
/* The drive or its filesystem is failing: touching it again can only hurt. */
static int fatal_io(int error) {
  return error == EIO || error == ESTALE || error == EBADF || error == EFAULT;
}
long bfpilot_stage_seconds(void) {
  struct timespec now;
  return clock_gettime(CLOCK_MONOTONIC, &now) ? 0 : (long)now.tv_sec;
}
/* After a restart of the console the same process numbers come back, often even
 * for BFpilot itself. The time in the name, seconds since the console started,
 * tells such a stage apart: it lies in the future, or before BFpilot began. */
static int left_behind(const char *name, const char *kind, long owner, long began,
                       int (*alive)(long pid)) {
  long created = strtol(strchr(name + strlen(kind) + 1, '-') + 1, NULL, 10);
  if(created > bfpilot_stage_seconds()) return 1;
  return owner == (long)getpid() ? created < began : !alive(owner);
}
int bfpilot_stage_sweep_base(const char *base, const char *kind,
                             int (*remove)(const char *path),
                             int (*alive)(long pid), long began) {
  struct stat base_st, entry_st;
  if(lstat(base, &base_st) != 0) return errno == ENOENT ? 0 : -errno;
  if(!S_ISDIR(base_st.st_mode)) return 0;
  DIR *dir = opendir(base);
  if(!dir) return -errno;
  int removed = 0, failure = 0;
  struct dirent *entry;
  /* Count rejected names too. A foreign directory must not turn startup
     cleanup into an unlimited scan. Leave excess stages for manual review. */
  for(unsigned seen = 0;; seen++) {
    errno = 0;
    entry = readdir(dir);
    if(!entry) { if(errno) failure = errno; break; }
    if(seen >= 4096) { failure = E2BIG; break; }
    long owner = bfpilot_stage_owner(entry->d_name, kind);
    if(owner < 0 || !left_behind(entry->d_name, kind, owner, began, alive)) continue;
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%s", base, entry->d_name);
    if(n < 0 || (size_t)n >= sizeof(path)) continue;
    if(lstat(path, &entry_st) != 0) {
      if(errno == ENOENT) continue;
      if(!failure || fatal_io(errno)) failure = errno;
      if(fatal_io(failure)) break;
      continue;
    }
    if(entry_st.st_dev != base_st.st_dev ||
       !(S_ISDIR(entry_st.st_mode) || S_ISREG(entry_st.st_mode))) continue;
    if(remove(path) == 0) removed++;
    else if(errno != ENOENT) {
      int error = errno ? errno : EIO;
      if(!failure || fatal_io(error)) failure = error;
      if(fatal_io(failure)) break;
    }
  }
  if(closedir(dir) != 0 && !failure) failure = errno;
  return failure ? -failure : removed;
}
int bfpilot_stage_sweep(const char *kind, int (*remove)(const char *path), long began) {
  int removed = bfpilot_stage_sweep_base("/data/BFpilot/staging", kind, remove,
                                         bfpilot_stage_process_alive, began);
  int failure = removed < 0 ? removed : 0;
  if(failure) removed = 0;
  /* One full or protected drive must not leave the others uncleaned. */
  for(int i = 0; i < 16 && !fatal_io(-failure); i++) {
    char base[48];
    snprintf(base, sizeof(base), "/mnt/%s%d/.bfpilot-staging", i & 1 ? "ext" : "usb", i / 2);
    int rc = bfpilot_stage_sweep_base(base, kind, remove, bfpilot_stage_process_alive, began);
    if(rc >= 0) removed += rc;
    else if(!failure || fatal_io(-rc)) failure = rc;
  }
  return failure ? failure : removed;
}
