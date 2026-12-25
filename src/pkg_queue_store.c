#include "pkg_queue_store.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fs_at.h"
#include "random_bytes.h"

#define QUEUE_FILE "current.bin"
#define QUEUE_TEMP ".current.tmp"
#define QUEUE_DAMAGED "damaged.bin"
#define QUEUE_LOCK ".owner"
#define FRAME_SIZE 16U
#define ADMISSION_SIZE 36U
#define ITEM_SIZE 77U
#define EVENT_SIZE 12U
#define QUEUE_MAX_BYTES (BFPILOT_PKG_MAX_PATHS * (3U * FRAME_SIZE + ADMISSION_SIZE + ITEM_SIZE + BFPILOT_PKG_PATH_CAPACITY + 2U * EVENT_SIZE))

enum queue_frame_kind { QUEUE_ADD = 1, QUEUE_EVENT = 2 };

static uint32_t decode_u32(const unsigned char *data) {
  return data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 |
         (uint32_t)data[3] << 24;
}

static void encode_u32(unsigned char *data, uint32_t value) {
  for(unsigned int i = 0; i < 4; i++) data[i] = (unsigned char)(value >> (8 * i));
}

static uint32_t fingerprint(const unsigned char *data, size_t size) {
  uint32_t hash = 2166136261U;
  while(size--) hash = (hash ^ *data++) * 16777619U;
  return hash;
}

static int exact_io(int fd, void *buffer, size_t size, int writing) {
  unsigned char *cursor = buffer;
  while(size) {
    ssize_t result = writing ? write(fd, cursor, size) : read(fd, cursor, size);
    if(result < 0 && errno == EINTR) continue;
    if(result <= 0) return result < 0 ? -errno : -EIO;
    cursor += result;
    size -= (size_t)result;
  }
  return 0;
}

static int checked_close(int fd, int result) {
  if(close(fd) && !result) return -errno;
  return result;
}

static int private_file(int fd, struct stat *st) {
  if(fstat(fd, st)) return -errno;
  if(!S_ISREG(st->st_mode) || (st->st_mode & 077) || st->st_nlink != 1 ||
     (st->st_uid != geteuid() && st->st_uid != 0) ||
     st->st_size < 0 || (uint64_t)st->st_size > QUEUE_MAX_BYTES) return -EACCES;
  return 0;
}

/* A recursive permission change made the store public, so its records can no
 * longer be trusted. Keep them aside and continue with an empty store. A queue
 * that another process still holds stays where it is. Takes over dir. */
static int replace_exposed(const char *path, int dir) {
  char parent[1024], saved[96];
  int length = snprintf(parent, sizeof(parent), "%s", path);
  char *leaf = length > 0 && (size_t)length < sizeof(parent) ? strrchr(parent, '/') : NULL;
  int rc = leaf && leaf != parent && leaf[1] ? 0 : -EINVAL;
  int owner = rc ? -1 : bfpilot_fs_openat(dir, QUEUE_LOCK, O_RDWR | O_NONBLOCK | O_NOFOLLOW, 0);
  if(!rc && owner < 0 && errno != ENOENT) rc = -errno;
  if(!rc && owner >= 0 && flock(owner, LOCK_EX | LOCK_NB)) rc = -errno;
  if(!rc) {
    *leaf++ = 0;
    rc = bfpilot_fs_isolate_store(parent, leaf, saved, sizeof(saved));
  }
  if(owner >= 0) (void)close(owner);
  (void)close(dir);
  return rc;
}

int bfpilot_pkg_queue_open(const char *path, int *directory, int *lock) {
  if(mkdir(path, 0700) && errno != EEXIST) return -errno;
  int dir = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if(dir < 0) return -errno;
  struct stat st;
  int rc = fstat(dir, &st) ? -errno : 0;
  if(!rc && S_ISDIR(st.st_mode) && (st.st_mode & 077) && st.st_uid == geteuid()) {
    dir = replace_exposed(path, dir);
    if(dir < 0) return dir;
    rc = fstat(dir, &st) ? -errno : 0;
  }
  if(!rc && (!S_ISDIR(st.st_mode) || (st.st_mode & 077) ||
             (st.st_uid != geteuid() && st.st_uid != 0))) rc = -EACCES;
  int owner = -1;
  if(!rc) {
    owner = bfpilot_fs_openat(dir, QUEUE_LOCK, O_RDWR | O_NONBLOCK | O_CREAT | O_NOFOLLOW, 0600);
    rc = owner < 0 ? -errno : private_file(owner, &st);
  }
  if(!rc && flock(owner, LOCK_EX | LOCK_NB)) rc = -errno;
  if(rc) {
    if(owner >= 0) (void)close(owner);
    (void)close(dir);
  } else {
    *directory = dir;
    *lock = owner;
  }
  return rc;
}

static int new_id(char id[BFPILOT_PKG_QUEUE_ID_CAPACITY]) {
  static const char hex[] = "0123456789abcdef";
  unsigned char random[16];
  int rc = bfpilot_random_bytes(random, sizeof(random));
  if(rc) return rc;
  for(size_t i = 0; i < sizeof(random); i++) {
    id[i * 2] = hex[random[i] >> 4];
    id[i * 2 + 1] = hex[random[i] & 15];
  }
  id[32] = 0;
  return 0;
}

/* Keeps items when memory runs out, so the queue stays usable. */
static int reserve_items(bfpilot_pkg_queue_t *queue, size_t count) {
  if(count <= queue->capacity) return 0;
  bfpilot_pkg_item_t *items = realloc(queue->items, count * sizeof(*items));
  if(!items) return -ENOMEM;
  queue->items = items;
  queue->capacity = count;
  return 0;
}

static int decode_admission(bfpilot_pkg_queue_t *queue, const unsigned char *data,
                            size_t size) {
  if(size < ADMISSION_SIZE) return -EPROTO;
  for(size_t i = 0; i < 32; i++)
    if(!((data[i] >= '0' && data[i] <= '9') || (data[i] >= 'a' && data[i] <= 'f')))
      return -EPROTO;
  if(queue->id[0] && memcmp(queue->id, data, 32)) return -EPROTO;
  size_t count = decode_u32(data + 32);
  if(!count || count > BFPILOT_PKG_MAX_PATHS - queue->count) return -EPROTO;
  if(reserve_items(queue, queue->count + count)) return -ENOMEM;
  const unsigned char *entry = data + ADMISSION_SIZE;
  size -= ADMISSION_SIZE;
  for(size_t i = 0; i < count; i++) {
    if(size < ITEM_SIZE) return -EPROTO;
    size_t path_size = decode_u32(entry);
    if(!path_size || path_size >= BFPILOT_PKG_PATH_CAPACITY ||
       path_size > size - ITEM_SIZE || memchr(entry + ITEM_SIZE, 0, path_size) ||
       !memchr(entry + 12, 0, sizeof(queue->items[0].info.content_id)) ||
       !memchr(entry + 61, 0, sizeof(queue->items[0].info.title_id)))
      return -EPROTO;
    bfpilot_pkg_item_t *item = queue->items + queue->count + i;
    memset(item, 0, sizeof(*item));
    item->info.size = decode_u32(entry + 4) | (uint64_t)decode_u32(entry + 8) << 32;
    memcpy(item->info.content_id, entry + 12, sizeof(item->info.content_id));
    memcpy(item->info.title_id, entry + 61, sizeof(item->info.title_id));
    memcpy(item->path, entry + ITEM_SIZE, path_size);
    entry += ITEM_SIZE + path_size;
    size -= ITEM_SIZE + path_size;
  }
  if(size) return -EPROTO;
  memcpy(queue->id, data, 32);
  queue->id[32] = 0;
  queue->count += count;
  return 0;
}

static int transition_valid(bfpilot_pkg_item_state_t old_state,
                            bfpilot_pkg_item_state_t state) {
  if(old_state == BFPILOT_PKG_ITEM_PENDING)
    return state == BFPILOT_PKG_ITEM_SUBMITTING || state == BFPILOT_PKG_ITEM_REJECTED ||
           state == BFPILOT_PKG_ITEM_UNATTEMPTED;
  return old_state == BFPILOT_PKG_ITEM_SUBMITTING &&
         state >= BFPILOT_PKG_ITEM_ACCEPTED && state <= BFPILOT_PKG_ITEM_UNATTEMPTED;
}

static int decode_event(bfpilot_pkg_queue_t *queue, const unsigned char *data,
                        size_t size) {
  if(size != EVENT_SIZE) return -EPROTO;
  size_t index = decode_u32(data);
  bfpilot_pkg_item_state_t state = decode_u32(data + 4);
  if(index >= queue->count || !transition_valid(queue->items[index].state, state))
    return -EPROTO;
  queue->items[index].state = state;
  queue->items[index].result = (int32_t)decode_u32(data + 8);
  return 0;
}

int bfpilot_pkg_queue_load(int directory, bfpilot_pkg_queue_t *queue) {
  queue->id[0] = 0;
  queue->count = 0;
  queue->journal_size = 0;
  int fd = bfpilot_fs_openat(directory, QUEUE_FILE, O_RDONLY | O_NONBLOCK | O_NOFOLLOW, 0);
  if(fd < 0) return errno == ENOENT ? 0 : -errno;
  struct stat st;
  int rc = private_file(fd, &st);
  while(!rc && (size_t)st.st_size - queue->journal_size >= FRAME_SIZE) {
    unsigned char frame[FRAME_SIZE];
    rc = exact_io(fd, frame, sizeof(frame), 0);
    if(rc) break;
    size_t size = decode_u32(frame + 8);
    unsigned int kind = decode_u32(frame + 4);
    if(memcmp(frame, "BPQ1", 4) || !size || size > QUEUE_MAX_BYTES ||
       (kind != QUEUE_ADD && kind != QUEUE_EVENT)) {
      rc = -EPROTO;
      break;
    }
    if(size > (size_t)st.st_size - queue->journal_size - FRAME_SIZE) break;
    unsigned char *data = malloc(size);
    if(!data) {
      rc = -ENOMEM;
      break;
    }
    rc = exact_io(fd, data, size, 0);
    if(!rc && fingerprint(data, size) != decode_u32(frame + 12)) rc = -EPROTO;
    if(!rc) rc = kind == QUEUE_ADD ? decode_admission(queue, data, size)
                                   : decode_event(queue, data, size);
    free(data);
    if(!rc) queue->journal_size += FRAME_SIZE + size;
  }
  if(!rc && !queue->count) rc = -EPROTO;
  return checked_close(fd, rc);
}

int bfpilot_pkg_queue_set_aside(int directory) {
  return bfpilot_fs_renameat(directory, QUEUE_FILE, directory, QUEUE_DAMAGED) ? -errno : 0;
}

static int store_frame(int directory, size_t previous_size, int replace,
                       unsigned int kind, void *data, size_t size) {
  if(size > QUEUE_MAX_BYTES - FRAME_SIZE ||
     previous_size > QUEUE_MAX_BYTES - FRAME_SIZE - size) return -EFBIG;
  unsigned char frame[FRAME_SIZE] = "BPQ1";
  encode_u32(frame + 4, kind);
  encode_u32(frame + 8, (uint32_t)size);
  encode_u32(frame + 12, fingerprint(data, size));
  int fd;
  if(replace) {
    if(bfpilot_fs_unlinkat(directory, QUEUE_TEMP, 0) && errno != ENOENT) return -errno;
    fd = bfpilot_fs_openat(directory, QUEUE_TEMP, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  } else {
    fd = bfpilot_fs_openat(directory, QUEUE_FILE, O_WRONLY | O_APPEND | O_NONBLOCK | O_NOFOLLOW, 0);
  }
  if(fd < 0) return -errno;
  struct stat st;
  int rc = private_file(fd, &st);
  if(!rc && (size_t)st.st_size != previous_size) rc = -ESTALE;
  if(!rc) rc = exact_io(fd, frame, sizeof(frame), 1);
  if(!rc) rc = exact_io(fd, data, size, 1);
  if(!rc && fsync(fd)) rc = -errno;
  rc = checked_close(fd, rc);
  if(replace) {
    if(!rc && bfpilot_fs_renameat(directory, QUEUE_TEMP, directory, QUEUE_FILE)) rc = -errno;
    if(rc) (void)bfpilot_fs_unlinkat(directory, QUEUE_TEMP, 0);
  }
  return rc;
}

int bfpilot_pkg_queue_add(int directory, bfpilot_pkg_queue_t *queue,
                          const bfpilot_pkg_item_t *items, size_t count,
                          int replace) {
  if(!count || count > BFPILOT_PKG_MAX_PATHS - (replace ? 0 : queue->count)) return -E2BIG;
  size_t size = ADMISSION_SIZE;
  for(size_t i = 0; i < count; i++) {
    size_t length = strnlen(items[i].path, sizeof(items[i].path));
    if(!length || length == sizeof(items[i].path)) return -EINVAL;
    size += ITEM_SIZE + length;
  }
  /* Before the journal is written: a queued package must always fit. */
  if(reserve_items(queue, (replace ? 0 : queue->count) + count)) return -ENOMEM;
  unsigned char *data = malloc(size);
  if(!data) return -ENOMEM;
  char id[BFPILOT_PKG_QUEUE_ID_CAPACITY];
  int rc = replace ? new_id(id) : 0;
  if(!replace) memcpy(id, queue->id, sizeof(id));
  if(!rc) {
    memcpy(data, id, 32);
    encode_u32(data + 32, (uint32_t)count);
    unsigned char *entry = data + ADMISSION_SIZE;
    for(size_t i = 0; i < count; i++) {
      size_t length = strlen(items[i].path);
      encode_u32(entry, (uint32_t)length);
      encode_u32(entry + 4, (uint32_t)items[i].info.size);
      encode_u32(entry + 8, (uint32_t)(items[i].info.size >> 32));
      memcpy(entry + 12, items[i].info.content_id, sizeof(items[i].info.content_id));
      memcpy(entry + 61, items[i].info.title_id, sizeof(items[i].info.title_id));
      memcpy(entry + ITEM_SIZE, items[i].path, length);
      entry += ITEM_SIZE + length;
    }
    rc = store_frame(directory, replace ? 0 : queue->journal_size, replace, QUEUE_ADD, data, size);
  }
  if(!rc) {
    if(replace) {
      memcpy(queue->id, id, sizeof(id));
      queue->count = 0;
      queue->journal_size = 0;
    }
    memcpy(queue->items + queue->count, items, count * sizeof(*items));
    queue->count += count;
    queue->journal_size += FRAME_SIZE + size;
  }
  free(data);
  return rc;
}

int bfpilot_pkg_queue_record(int directory, bfpilot_pkg_queue_t *queue,
                              size_t index, bfpilot_pkg_item_state_t state,
                              int32_t result) {
  if(index >= queue->count || !transition_valid(queue->items[index].state, state))
    return -EINVAL;
  unsigned char data[EVENT_SIZE];
  encode_u32(data, (uint32_t)index);
  encode_u32(data + 4, state);
  encode_u32(data + 8, (uint32_t)result);
  int rc = store_frame(directory, queue->journal_size, 0, QUEUE_EVENT, data, sizeof(data));
  if(!rc) {
    queue->items[index].state = state;
    queue->items[index].result = result;
    queue->journal_size += FRAME_SIZE + sizeof(data);
  }
  return rc;
}
