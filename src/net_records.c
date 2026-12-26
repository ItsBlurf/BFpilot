#include "net_records.h"
#include "fs_at.h"
#include "path_ops.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifndef BFPILOT_NET_DIR
#define BFPILOT_NET_DIR "/data/BFpilot/network"
#endif

#define NET_RECORDS_MAX 32
#define NET_RECORD_ID_LEN 16
#define NET_RECORD_PREFIX "net-"
#define NET_RECORD_SUFFIX ".cfg"

typedef struct {
  char version[16];
  bfpilot_net_record_t value;
} net_record_disk_t;

static pthread_mutex_t records_lock = PTHREAD_MUTEX_INITIALIZER;
static const char record_version[16] = "BFPILOT_NET_V1";

void bfpilot_net_record_clear(bfpilot_net_record_t *record) {
  volatile unsigned char *cursor = (unsigned char *)record;
  for (size_t i = 0; i < sizeof(*record); ++i)
    cursor[i] = 0;
}

int bfpilot_net_id_valid(const char *id) {
  return id && strlen(id) == NET_RECORD_ID_LEN &&
         strspn(id, "0123456789abcdef") == NET_RECORD_ID_LEN;
}

int bfpilot_net_path(const char *path) {
  return path && (!strcmp(path, "/net") || !strncmp(path, "/net/", 5));
}

int bfpilot_net_validate_path(const char *path) {
  if (!bfpilot_net_path(path) || !bfpilot_path_is_safe(path) || strlen(path) >= 1024)
    return -EINVAL;
  if (!strcmp(path, "/net") || !strcmp(path, "/net/"))
    return 0;
  char id[NET_RECORD_ID_LEN + 1];
  const char *end = strchr(path + 5, '/');
  size_t length = end ? (size_t)(end - (path + 5)) : strlen(path + 5);
  if (length != NET_RECORD_ID_LEN)
    return -EINVAL;
  memcpy(id, path + 5, length);
  id[length] = 0;
  return bfpilot_net_id_valid(id) ? 0 : -EINVAL;
}

static int text_valid(const char *text, size_t capacity, int optional) {
  size_t n = strnlen(text, capacity);
  if (n == capacity || (!n && !optional))
    return 0;
  for (size_t i = 0; i < n;) {
    unsigned char c = (unsigned char)text[i];
    if (c < 32 || c == 127)
      return 0;
    size_t width = bfpilot_utf8_sequence_length((const unsigned char *)text + i);
    if (!width)
      return 0;
    i += width;
  }
  return 1;
}

int bfpilot_net_record_config(const bfpilot_net_record_t *record,
                             bfpilot_net_config_t *config) {
  if (!record || !config ||
      !text_valid(record->protocol, sizeof(record->protocol), 0) ||
      !text_valid(record->label, sizeof(record->label), 0) ||
      !text_valid(record->server, sizeof(record->server), 0) ||
      !text_valid(record->base, sizeof(record->base), 0) ||
      !text_valid(record->user, sizeof(record->user), 1) ||
      !text_valid(record->password, sizeof(record->password), 1))
    return -EINVAL;
  if (!strcmp(record->protocol, "ftp"))
    config->protocol = BFPILOT_NET_FTP;
  else if (!strcmp(record->protocol, "webdav"))
    config->protocol = BFPILOT_NET_WEBDAV;
  else
    return -EINVAL;
  config->server = record->server;
  config->base = record->base;
  config->user = record->user;
  config->password = record->password;
  return 0;
}

static int directory_open(int create) {
  if (create && mkdir(BFPILOT_NET_DIR, 0700) && errno != EEXIST)
    return -errno;
  int directory = open(BFPILOT_NET_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if (directory < 0)
    return -errno;
  struct stat st;
  int rc = fstat(directory, &st) ? -errno : 0;
  if (!rc && st.st_uid != geteuid() && st.st_uid != 0)
    rc = -EACCES;
  /* A recursive permission change on /data opens this folder too. Close it
     again, as the SMB list beside it does. Refusing would hide every
     saved connection until the mode is corrected by hand. */
  if (!rc && (st.st_mode & 077u) && fchmod(directory, 0700))
    rc = -errno;
  if (rc) {
    close(directory);
    return rc;
  }
  return directory;
}

static void record_name(const char *id, char name[25]) {
  snprintf(name, 25, NET_RECORD_PREFIX "%s" NET_RECORD_SUFFIX, id);
}

static int read_full(int fd, void *data, size_t length) {
  unsigned char *bytes = data;
  size_t done = 0;
  while (done < length) {
    ssize_t n = read(fd, bytes + done, length - done);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return n < 0 ? -errno : -EIO;
    done += (size_t)n;
  }
  return 0;
}

static int write_full(int fd, const void *data, size_t length) {
  const unsigned char *bytes = data;
  size_t done = 0;
  while (done < length) {
    ssize_t n = write(fd, bytes + done, length - done);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return n < 0 ? -errno : -EIO;
    done += (size_t)n;
  }
  return 0;
}

static int record_read(int directory, const char *id, bfpilot_net_record_t *out) {
  char name[25];
  record_name(id, name);
  int fd = bfpilot_fs_openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK, 0);
  if (fd < 0)
    return -errno;
  net_record_disk_t disk;
  struct stat st;
  int rc = fstat(fd, &st) ? -errno : 0;
  if (!rc && (!S_ISREG(st.st_mode) || st.st_nlink != 1 ||
              (st.st_uid != geteuid() && st.st_uid != 0) ||
              st.st_size != sizeof(disk)))
    rc = -EINVAL;
  if (!rc && (st.st_mode & 077u) && fchmod(fd, 0600))
    rc = -errno;
  if (!rc)
    rc = read_full(fd, &disk, sizeof(disk));
  if (close(fd) && !rc)
    rc = -errno;
  bfpilot_net_config_t config;
  if (!rc && (memcmp(disk.version, record_version, sizeof(record_version)) ||
              memcmp(disk.value.id, id, sizeof(disk.value.id))))
    rc = -EINVAL;
  if (!rc)
    rc = bfpilot_net_record_config(&disk.value, &config);
  if (!rc)
    *out = disk.value;
  bfpilot_net_record_clear(&disk.value);
  return rc;
}

int bfpilot_net_record_get(const char *id, bfpilot_net_record_t *out) {
  if (!out || !bfpilot_net_id_valid(id))
    return -EINVAL;
  int directory = directory_open(0);
  if (directory < 0)
    return directory;
  int rc = record_read(directory, id, out);
  if (close(directory) && !rc)
    rc = -errno;
  return rc;
}

static int record_walk(int directory, int (*each)(const char *, void *), void *context) {
  int reader = bfpilot_fs_dup(directory);
  if (reader < 0)
    return -errno;
  DIR *dir = fdopendir(reader);
  if (!dir) {
    int rc = -errno;
    close(reader);
    return rc;
  }
  unsigned count = 0;
  int rc = 0;
  while (!rc) {
    errno = 0;
    struct dirent *item = readdir(dir);
    if (!item) {
      rc = -errno;
      break;
    }
    if (strlen(item->d_name) != 24 ||
        strncmp(item->d_name, NET_RECORD_PREFIX, 4) ||
        strcmp(item->d_name + 20, NET_RECORD_SUFFIX))
      continue;
    char id[NET_RECORD_ID_LEN + 1];
    memcpy(id, item->d_name + 4, NET_RECORD_ID_LEN);
    id[NET_RECORD_ID_LEN] = 0;
    if (!bfpilot_net_id_valid(id))
      continue;
    if (++count > NET_RECORDS_MAX)
      rc = -E2BIG;
    else if (each)
      rc = each(id, context);
  }
  if (closedir(dir) && !rc)
    rc = -errno;
  return rc ? rc : (int)count;
}

struct enumeration {
  int directory;
  int (*each)(const bfpilot_net_record_t *, int, void *);
  void *context;
};

static int record_list_item(const char *id, void *context) {
  struct enumeration *list = context;
  bfpilot_net_record_t record;
  int rc = record_read(list->directory, id, &record);
  if (!rc) {
    int has_password = !!record.password[0];
    memset(record.password, 0, sizeof(record.password));
    rc = list->each(&record, has_password, list->context);
  }
  bfpilot_net_record_clear(&record);
  /* One damaged record must not hide the other connections. */
  return rc == -ENOENT || rc == -EINVAL ? 0 : rc;
}

int bfpilot_net_records(int (*each)(const bfpilot_net_record_t *, int, void *),
                        void *context) {
  if (!each)
    return -EINVAL;
  int directory = directory_open(0);
  if (directory < 0)
    return directory == -ENOENT ? 0 : directory;
  struct enumeration list = {directory, each, context};
  int rc = record_walk(directory, record_list_item, &list);
  if (close(directory) && rc >= 0)
    rc = -errno;
  return rc < 0 ? rc : 0;
}

static int random_id(char id[NET_RECORD_ID_LEN + 1]) {
  int fd = open("/dev/urandom", O_RDONLY);
  if (fd < 0)
    return -errno;
  unsigned char bytes[NET_RECORD_ID_LEN / 2];
  int rc = read_full(fd, bytes, sizeof(bytes));
  if (close(fd) && !rc)
    rc = -errno;
  if (!rc)
    for (size_t i = 0; i < sizeof(bytes); ++i)
      snprintf(id + i * 2, 3, "%02x", bytes[i]);
  return rc;
}

static int record_write(int directory, const bfpilot_net_record_t *record) {
  char name[25];
  char temporary[48], suffix[NET_RECORD_ID_LEN + 1];
  record_name(record->id, name);
  int rc = random_id(suffix);
  if (rc)
    return rc;
  snprintf(temporary, sizeof(temporary), "%s.%s.tmp", name, suffix);
  int fd = bfpilot_fs_openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  if (fd < 0)
    return -errno;
  net_record_disk_t disk;
  memcpy(disk.version, record_version, sizeof(record_version));
  disk.value = *record;
  rc = write_full(fd, &disk, sizeof(disk));
  bfpilot_net_record_clear(&disk.value);
  if (!rc && fsync(fd))
    rc = -errno;
  if (close(fd) && !rc)
    rc = -errno;
  if (!rc && bfpilot_fs_renameat(directory, temporary, directory, name))
    rc = -errno;
  if (rc)
    (void)bfpilot_fs_unlinkat(directory, temporary, 0);
  return rc;
}

int bfpilot_net_record_save(bfpilot_net_record_t *record, int keep_password) {
  if (!record || !text_valid(record->id, sizeof(record->id), 1) ||
      (record->id[0] && !bfpilot_net_id_valid(record->id)) ||
      (keep_password && !record->id[0]))
    return -EINVAL;
  bfpilot_net_config_t config;
  int rc = bfpilot_net_record_config(record, &config);
  if (rc)
    return rc;
  bfpilot_net_t *validation = NULL;
  rc = bfpilot_net_open(&config, &validation);
  bfpilot_net_close(validation);
  if (rc)
    return rc;
  int directory = directory_open(1);
  if (directory < 0)
    return directory;
  pthread_mutex_lock(&records_lock);
  if (record->id[0]) {
    bfpilot_net_record_t previous;
    rc = record_read(directory, record->id, &previous);
    if (!rc && keep_password) {
      if (previous.password[0] && (strcmp(record->server, previous.server) ||
          strcmp(record->protocol, previous.protocol) || strcmp(record->user, previous.user)))
        rc = -EINVAL;
      else
        memcpy(record->password, previous.password, sizeof(record->password));
    }
    bfpilot_net_record_clear(&previous);
  } else {
    int count = record_walk(directory, NULL, NULL);
    if (count < 0)
      rc = count;
    else if (count == NET_RECORDS_MAX)
      rc = -ENOSPC;
    else if (!(rc = random_id(record->id))) {
      char name[25];
      struct stat st;
      record_name(record->id, name);
      rc = bfpilot_fs_fstatat(directory, name, &st, AT_SYMLINK_NOFOLLOW) == 0 ? -EEXIST :
           errno == ENOENT ? 0 : -errno;
    }
  }
  if (!rc)
    rc = record_write(directory, record);
  pthread_mutex_unlock(&records_lock);
  if (close(directory) && !rc)
    rc = -errno;
  return rc;
}

int bfpilot_net_record_remove(const char *id) {
  if (!bfpilot_net_id_valid(id))
    return -EINVAL;
  int directory = directory_open(0);
  if (directory < 0)
    return directory;
  char name[25];
  record_name(id, name);
  pthread_mutex_lock(&records_lock);
  int rc = bfpilot_fs_unlinkat(directory, name, 0) ? -errno : 0;
  pthread_mutex_unlock(&records_lock);
  if (close(directory) && !rc)
    rc = -errno;
  return rc;
}
