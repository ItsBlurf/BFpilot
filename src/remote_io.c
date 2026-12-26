/* Bounded endpoint primitives for mixed local/SMB workers. Original local
 * transfer fast paths remain separate. No process-wide libc interposition. */
#include "remote_io.h"
#ifdef BFPILOT_ENABLE_NET_READ
#include "net_records.h"
#endif
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
#include "ntfs_mount.h"
#endif
#include "fs_at.h"
#include "path_ops.h"
#include "smb.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/statvfs.h>
#include <unistd.h>

// libsmb2 public headers require time_t and SMB protocol types first.
#include <smb2/smb2.h>

#include <smb2/libsmb2.h>

#include <poll.h>
#include <sys/socket.h>

struct bfpilot_io {
  bfpilot_smb_session_t *session;
  struct smb2_context *smb;
  char prefix[1024];
  dev_t device;
  int ntfs_image;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  struct bfpilot_ntfs_lease *ntfs_lease;
#endif
#ifdef BFPILOT_ENABLE_NET_READ
  bfpilot_net_t *network;
#endif
};
struct bfpilot_io_file {
  bfpilot_io_t *endpoint;
  int fd;
  struct smb2fh *remote;
  struct smb_queue *queue;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  uint64_t ntfs_id;
  off_t ntfs_offset;
#endif
#ifdef BFPILOT_ENABLE_NET_READ
  char *network_path;
  struct stat network_stat;
  off_t network_offset;
  char source_etag[BFPILOT_NET_ETAG_MAX];
  int network_confirmed; /* whole file came in one response matching network_stat */
#endif
};
#if defined(BFPILOT_ENABLE_NET_READ) || defined(BFPILOT_ENABLE_NTFS_IMAGE)
struct snapshot_row {
  struct stat metadata;
  char name[256];
};
#endif
struct bfpilot_io_dir {
  bfpilot_io_t *endpoint;
  DIR *local;
  struct smb2dir *remote;
  unsigned count;
  int partial;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  uint64_t ntfs_id;
#endif
#if defined(BFPILOT_ENABLE_NET_READ) || defined(BFPILOT_ENABLE_NTFS_IMAGE)
  struct snapshot_row *rows;
  size_t row_count;
  size_t row_capacity;
#endif
};

#include "smb_queue.inc"

int bfpilot_io_virtual_path(const char *path) {
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if (bfpilot_ntfs_path(path))
    return 1;
#endif
  return bfpilot_smb_path(path) || bfpilot_io_network_path(path);
}

int bfpilot_io_network_path(const char *path) {
#ifdef BFPILOT_ENABLE_NET_READ
  return bfpilot_net_path(path);
#else
  (void)path;
  return 0;
#endif
}

int bfpilot_io_validate_virtual_path(const char *path) {
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if (bfpilot_ntfs_path(path))
    return bfpilot_ntfs_root_length(path, 0) ? 0 : -EINVAL;
#endif
#ifdef BFPILOT_ENABLE_NET_READ
  if (bfpilot_net_path(path))
    return bfpilot_net_validate_path(path);
#endif
  return bfpilot_smb_validate_path(path);
}

#ifdef BFPILOT_ENABLE_NET_READ
static const char *network_relative(const bfpilot_io_t *endpoint, const char *path) {
  size_t len = strlen(endpoint->prefix);
  return path && !strncmp(path, endpoint->prefix, len) &&
         (!path[len] || path[len] == '/') ? path + len : NULL;
}

int bfpilot_io_network_endpoint(const char *root, const bfpilot_net_config_t *config,
                               bfpilot_io_t **out) {
  if (!out)
    return -EINVAL;
  *out = NULL;
  if (!root || strncmp(root, "/net/", 5) || !root[5] || strchr(root + 5, '/') ||
      strlen(root) >= sizeof(((bfpilot_io_t *)0)->prefix) || !bfpilot_path_is_safe(root))
    return -EINVAL;
  bfpilot_io_t *endpoint = calloc(1, sizeof(*endpoint));
  if (!endpoint)
    return -ENOMEM;
  int rc = bfpilot_net_open(config, &endpoint->network);
  if (rc) {
    free(endpoint);
    return rc;
  }
  strcpy(endpoint->prefix, root);
  *out = endpoint;
  return 0;
}
#endif

static int network_endpoint(const bfpilot_io_t *endpoint) {
#ifdef BFPILOT_ENABLE_NET_READ
  return endpoint->network != NULL;
#else
  (void)endpoint;
  return 0;
#endif
}

int bfpilot_io_seek(bfpilot_io_file_t *file, off_t offset) {
  if (!file || offset < 0) return -EINVAL;
  if (file->queue) return -EBUSY;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if (file->endpoint->ntfs_image) {
    file->ntfs_offset = offset;
    return 0;
  }
#endif
#ifdef BFPILOT_ENABLE_NET_READ
  if (file->network_path) {
    file->network_offset = offset;
    return 0;
  }
#endif
  if (file->remote) {
    int64_t rc = smb2_lseek(file->endpoint->smb, file->remote, offset,
                            SEEK_SET, NULL);
    return rc < 0 ? (int)rc : 0;
  }
  return lseek(file->fd, offset, SEEK_SET) < 0 ? -errno : 0;
}
static int remote_path(bfpilot_io_t *endpoint, const char *path,
                       const char **relative) {
  if (!endpoint || !path || !endpoint->smb)
    return -EINVAL;
  int rc = bfpilot_smb_validate_path(path);
  if (rc)
    return rc;
  size_t n = strlen(endpoint->prefix);
  if (strncmp(path, endpoint->prefix, n) || (path[n] && path[n] != '/'))
    return -EXDEV;
  *relative = path + n + (path[n] == '/');
  return 0;
}
int bfpilot_io_endpoint(const char *path, bfpilot_io_t **out) {
  *out = NULL;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if (bfpilot_ntfs_path(path)) {
    size_t root_length = bfpilot_ntfs_root_length(path, 0);
    if (!root_length || strlen(path) >= 1024)
      return -EINVAL;
    bfpilot_io_t *endpoint = calloc(1, sizeof(*endpoint));
    if (!endpoint)
      return -ENOMEM;
    int rc = bfpilot_ntfs_lease_acquire(path, &endpoint->ntfs_lease);
    if (rc) {
      free(endpoint);
      return rc;
    }
    endpoint->ntfs_image = 1;
    endpoint->device = (dev_t)0x80000000u;
    memcpy(endpoint->prefix, path, root_length);
    *out = endpoint;
    return 0;
  }
#endif
  if (!bfpilot_path_is_safe(path) || strlen(path) >= 1024)
    return -EINVAL;
#ifdef BFPILOT_ENABLE_NET_READ
  if (bfpilot_net_path(path)) {
    int rc = bfpilot_net_validate_path(path);
    if (rc || strlen(path) < 21)
      return rc ? rc : -ENOENT;
    char root[22];
    memcpy(root, path, sizeof(root) - 1);
    root[sizeof(root) - 1] = 0;
    bfpilot_net_record_t record;
    rc = bfpilot_net_record_get(root + 5, &record);
    bfpilot_net_config_t config;
    if (!rc)
      rc = bfpilot_net_record_config(&record, &config);
    if (!rc)
      rc = bfpilot_io_network_endpoint(root, &config, out);
    bfpilot_net_record_clear(&record);
    return rc;
  }
#endif
  bfpilot_io_t *endpoint = calloc(1, sizeof(*endpoint));
  if (!endpoint)
    return -ENOMEM;
  if (bfpilot_smb_path(path)) {
    int rc = bfpilot_smb_connect(path, &endpoint->session);
    if (rc) {
      free(endpoint);
      return rc;
    }
    endpoint->smb = bfpilot_smb_context(endpoint->session);
    const char *relative = bfpilot_smb_relative(endpoint->session);
    size_t prefix = strlen(path) - strlen(relative);
    while (prefix && path[prefix - 1] == '/')
      prefix--;
    memcpy(endpoint->prefix, path, prefix);
    endpoint->prefix[prefix] = 0;
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < prefix; i++)
      hash = (hash ^ (unsigned char)path[i]) * 16777619u;
    endpoint->device = (dev_t)(0x40000000u | (hash & 0x3fffffffu));
  }
  *out = endpoint;
  return 0;
}
void bfpilot_io_end(bfpilot_io_t *endpoint) {
  if (!endpoint)
    return;
  bfpilot_smb_disconnect(endpoint->session);
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  bfpilot_ntfs_lease_release(endpoint->ntfs_lease);
#endif
#ifdef BFPILOT_ENABLE_NET_READ
  bfpilot_net_close(endpoint->network);
#endif
  free(endpoint);
}
int bfpilot_io_remote(const bfpilot_io_t *endpoint) {
  return endpoint && (endpoint->smb || endpoint->ntfs_image || network_endpoint(endpoint));
}
const char *bfpilot_io_root(const bfpilot_io_t *endpoint) {
  return bfpilot_io_remote(endpoint) ? endpoint->prefix : "/";
}
int bfpilot_io_space(bfpilot_io_t *endpoint, const char *path,
                     bfpilot_io_space_t *out) {
  if(!endpoint || !path || !out)return -EINVAL;
  memset(out,0,sizeof(*out));
  if (endpoint->ntfs_image)
    return -EROFS;
#ifdef BFPILOT_ENABLE_NET_READ
  if(network_endpoint(endpoint)) {
    const char *relative = network_relative(endpoint, path);
    if(!relative) return -EXDEV;
    uint64_t used = 0, available = 0;
    int rc = bfpilot_net_space(endpoint->network, relative, &used, &available);
    if(rc) return rc;
    if(used > UINT64_MAX - available) return -EOVERFLOW;
    out->total = used + available;
    out->available = available;
    out->free_bytes = available;
    return 0;
  }
#endif
  uint64_t block,blocks,free_blocks,available_blocks;
  if(endpoint->smb) {
    const char *relative;int rc=remote_path(endpoint,path,&relative);
    if(rc)return rc;
    struct smb2_statvfs vfs;
    rc=smb2_statvfs(endpoint->smb,relative,&vfs);if(rc)return rc;
    block=vfs.f_frsize?vfs.f_frsize:vfs.f_bsize;
    blocks=vfs.f_blocks;free_blocks=vfs.f_bfree;available_blocks=vfs.f_bavail;
  } else {
    struct statvfs vfs;if(statvfs(path,&vfs))return -errno;
    block=vfs.f_frsize?vfs.f_frsize:vfs.f_bsize;
    blocks=vfs.f_blocks;free_blocks=vfs.f_bfree;available_blocks=vfs.f_bavail;
  }
  if(!block)return -EIO;
  if(blocks>UINT64_MAX/block || free_blocks>UINT64_MAX/block ||
     available_blocks>UINT64_MAX/block)return -EOVERFLOW;
  out->total=blocks*block;
  out->free_bytes=free_blocks>blocks?out->total:free_blocks*block;
  out->available=available_blocks*block;
  if(out->available>out->free_bytes)out->available=out->free_bytes;
  return 0;
}
#ifdef BFPILOT_ENABLE_NET_READ
int bfpilot_io_can_create_file(const bfpilot_io_t *endpoint) {
  return endpoint && bfpilot_net_can_create_file(endpoint->network);
}

int bfpilot_io_is_ftp(const bfpilot_io_t *endpoint) {
  return endpoint && bfpilot_net_is_ftp(endpoint->network);
}

void bfpilot_io_enable_ftp_relay(bfpilot_io_t *destination, const bfpilot_io_t *source) {
  if (destination && bfpilot_io_is_ftp(source))
    bfpilot_net_enable_ftp_relay(destination->network);
}

int bfpilot_io_ftp_readback(bfpilot_io_t *endpoint, const char *path, off_t length,
                            void (*sink)(void *, const void *, size_t),
                            int (*cancelled)(void), void *context) {
  if (!bfpilot_io_is_ftp(endpoint)) return -ENOTSUP;
  const char *relative = network_relative(endpoint, path);
  return relative ? bfpilot_net_ftp_readback(endpoint->network, relative, length,
                                             sink, cancelled, context) : -EXDEV;
}

int bfpilot_io_ftp_rename_approved(bfpilot_io_t *endpoint, const char *source,
                                 const char *destination, int overwrite, int (*cancelled)(void)) {
  if (!endpoint || !endpoint->network)
    return -ENOTSUP;
  const char *from = network_relative(endpoint, source);
  const char *to = network_relative(endpoint, destination);
  if (!from || !to)
    return -EXDEV;
  return bfpilot_net_ftp_rename_approved(endpoint->network, from, to, overwrite, cancelled);
}

int bfpilot_io_store_ftp_member(bfpilot_io_t *endpoint, const char *stage,
                                 const char *path, off_t length,
                                 ssize_t (*read)(void *, size_t, void *),
                                 int (*cancelled)(void *), void *context) {
  if (!bfpilot_io_is_ftp(endpoint)) return -ENOTSUP;
  size_t root_length = strlen(stage);
  if (strncmp(path, stage, root_length) || path[root_length] != '/') return -EXDEV;
  const char *relative = network_relative(endpoint, path);
  if (!relative) return -EXDEV;
  struct stat st;
  int rc = bfpilot_net_stat(endpoint->network, relative, &st);
  if (rc != -ENOENT) return rc ? rc : -EEXIST;
  return bfpilot_net_store(endpoint->network, relative, length, 0, read, cancelled, context);
}

int bfpilot_io_store_new(bfpilot_io_t *endpoint, const char *path, off_t length,
                        ssize_t (*source)(void *, size_t, void *),
                        int (*cancelled)(void *), void *context) {
  if (!bfpilot_io_can_create_file(endpoint))
    return -ENOTSUP;
  const char *relative = network_relative(endpoint, path);
  return relative ? bfpilot_net_store(endpoint->network, relative, length, 1,
                                      source, cancelled, context) : -EXDEV;
}

int bfpilot_io_store_named_ftp(bfpilot_io_t *endpoint, const char *path, off_t length,
                               ssize_t (*read)(void *, size_t, void *),
                               int (*cancelled)(void *), int (*remember)(void *, const char *),
                               int (*ready)(void *), int overwrite, void *context,
                               char *staged, size_t capacity) {
  if (!endpoint || !endpoint->network) return -ENOTSUP;
  const char *relative = network_relative(endpoint, path);
  if (!relative) return -EXDEV;
  size_t prefix = strlen(endpoint->prefix);
  if (capacity <= prefix) return -ENAMETOOLONG;
  int rc = bfpilot_net_store_named_ftp(endpoint->network, relative, length, read,
                                       cancelled, remember, ready, overwrite, context,
                                       staged + prefix, capacity - prefix);
  if (staged[prefix]) memcpy(staged, endpoint->prefix, prefix);
  return rc;
}

int bfpilot_io_store_unique_ftp(bfpilot_io_t *endpoint, const char *path,
                               off_t length, ssize_t (*read)(void *, size_t, void *),
                               int (*cancelled)(void *), void *context,
                               char *stored, size_t capacity) {
  if (!endpoint || !endpoint->network)
    return -ENOTSUP;
  const char *relative = network_relative(endpoint, path);
  if (!relative) return -EXDEV;
  if (!*relative) relative = "/";
  return bfpilot_net_store_unique_ftp(endpoint->network, relative, length, read,
                                     cancelled, context, stored, capacity);
}

int bfpilot_io_dav_text_get(bfpilot_io_t *endpoint, const char *path, size_t limit,
                            char **data, size_t *size, bfpilot_dav_text_version_t *version) {
  if (!bfpilot_io_can_create_file(endpoint))
    return -ENOTSUP;
  const char *relative = network_relative(endpoint, path);
  return relative ? bfpilot_net_dav_text_get(endpoint->network, relative, limit,
                                             data, size, version) : -EXDEV;
}

int bfpilot_io_ftp_text_get(bfpilot_io_t *endpoint, const char *path, size_t limit,
                            char **data, size_t *size, uint64_t *scope) {
  if (!endpoint || !endpoint->network) return -ENOTSUP;
  const char *relative = network_relative(endpoint, path);
  return relative ? bfpilot_net_ftp_text_get(endpoint->network, relative, limit, data, size, scope) : -EXDEV;
}

int bfpilot_io_ftp_text_put(bfpilot_io_t *endpoint, const char *path, const char *data,
                            size_t size, const char *expected, size_t expected_size,
                            int (*cancelled)(void), uint64_t *scope, char *stage, size_t capacity) {
  if (!endpoint || !endpoint->network) return -ENOTSUP;
  const char *relative = network_relative(endpoint, path);
  if (!relative) return -EXDEV;
  size_t prefix = strlen(endpoint->prefix);
  if (capacity <= prefix) return -ENAMETOOLONG;
  stage[prefix] = 0;
  int rc = bfpilot_net_ftp_text_put(endpoint->network, relative, data, size, expected, expected_size,
                                    cancelled, scope, stage + prefix, capacity - prefix);
  if (stage[prefix]) memcpy(stage, endpoint->prefix, prefix);
  return rc;
}

int bfpilot_io_dav_text_put(bfpilot_io_t *endpoint, const char *path,
                            const char *data, size_t size,
                            const bfpilot_dav_text_version_t *before,
                            bfpilot_dav_text_version_t *after) {
  if (!bfpilot_io_can_create_file(endpoint))
    return -ENOTSUP;
  const char *relative = network_relative(endpoint, path);
  return relative ? bfpilot_net_dav_text_put(endpoint->network, relative,
                                             data, size, before, after) : -EXDEV;
}
#endif

int bfpilot_io_mkdirs(bfpilot_io_t *endpoint,const char *path,mode_t mode) {
  if(!endpoint||!path||strlen(path)>=1024||!bfpilot_path_is_safe(path))return -EINVAL;
  char buffer[1024];snprintf(buffer,sizeof(buffer),"%s",path);
  size_t start=bfpilot_io_remote(endpoint)?strlen(endpoint->prefix):1;
  if(endpoint->smb){const char *relative;int rc=remote_path(endpoint,path,&relative);if(rc)return rc;}
#ifdef BFPILOT_ENABLE_NET_READ
  if(network_endpoint(endpoint) && !network_relative(endpoint,path))return -EXDEV;
#endif
  for(size_t i=start;i<=strlen(path);i++) {
    if(buffer[i]!='/'&&buffer[i])continue;
    char saved=buffer[i];buffer[i]=0;
    if(buffer[0]) {
      struct stat st;int rc=bfpilot_io_lstat(endpoint,buffer,&st);
      if(rc==-ENOENT)rc=bfpilot_io_mkdir(endpoint,buffer,mode);
      else if(!rc&&!S_ISDIR(st.st_mode))rc=-ENOTDIR;
      if(rc){buffer[i]=saved;return rc;}
    }
    buffer[i]=saved;
  }
  return 0;
}
static int convert_stat(bfpilot_io_t *endpoint,
                        const struct smb2_stat_64 *source, struct stat *out) {
  if (source->smb2_size > LLONG_MAX || source->smb2_mtime > LLONG_MAX ||
      source->smb2_ctime > LLONG_MAX)
    return -EOVERFLOW;
  memset(out, 0, sizeof(*out));
  out->st_dev = endpoint->device;
  out->st_ino = source->smb2_ino;
  out->st_size = (off_t)source->smb2_size;
  out->st_nlink = source->smb2_nlink;
  if (source->smb2_type == SMB2_TYPE_DIRECTORY)
    out->st_mode = S_IFDIR | 0777;
  else if (source->smb2_type == SMB2_TYPE_FILE)
    out->st_mode = S_IFREG | 0666;
  else if (source->smb2_type == SMB2_TYPE_LINK)
    out->st_mode = S_IFLNK;
  else
    return -ENOTSUP;
  out->st_mtim.tv_sec = source->smb2_mtime;
  out->st_mtim.tv_nsec = source->smb2_mtime_nsec;
  out->st_ctim.tv_sec = source->smb2_ctime;
  out->st_ctim.tv_nsec = source->smb2_ctime_nsec;
  return 0;
}
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
static int ntfs_stat(bfpilot_io_t *endpoint, const struct bfntfs_entry *entry,
                     struct stat *out) {
  if (entry->size > LLONG_MAX)
    return -EOVERFLOW;
  memset(out, 0, sizeof(*out));
  out->st_dev = endpoint->device;
  out->st_ino = (ino_t)entry->id;
  out->st_nlink = 1;
  out->st_size = (off_t)entry->size;
  out->st_mtim.tv_sec = entry->modified;
  out->st_ctim = out->st_mtim;
  switch (entry->kind) {
  case BFNTFS_FILE: out->st_mode = S_IFREG | 0444; return 0;
  case BFNTFS_DIRECTORY: out->st_mode = S_IFDIR | 0555; return 0;
  case BFNTFS_REPARSE: out->st_mode = S_IFLNK; return 0;
  default: return -ENOTSUP;
  }
}

static int ntfs_resolve(const bfpilot_io_t *endpoint, const char *path,
                        struct bfntfs_entry *entry) {
  size_t prefix = strlen(endpoint->prefix);
  if (strncmp(path, endpoint->prefix, prefix) || (path[prefix] && path[prefix] != '/'))
    return -EXDEV;
  return bfpilot_ntfs_resolve(path, entry);
}
#endif

int bfpilot_io_lstat(bfpilot_io_t *endpoint, const char *path,
                     struct stat *out) {
  if (!endpoint || !path || !out)
    return -EINVAL;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if (endpoint->ntfs_image) {
    struct bfntfs_entry entry;
    int rc = ntfs_resolve(endpoint, path, &entry);
    return rc ? rc : ntfs_stat(endpoint, &entry, out);
  }
#endif
#ifdef BFPILOT_ENABLE_NET_READ
  if (endpoint->network) {
    const char *relative = network_relative(endpoint, path);
    return relative ? bfpilot_net_stat(endpoint->network, relative, out) : -EXDEV;
  }
#endif
  if (!endpoint->smb)
    return lstat(path, out) == 0 ? 0 : -errno;
  const char *relative;
  int rc = remote_path(endpoint, path, &relative);
  if (rc)
    return rc;
  struct smb2_stat_64 st;
  rc = smb2_lstat(endpoint->smb, relative, &st);
  return rc ? rc : convert_stat(endpoint, &st, out);
}
int bfpilot_io_open(bfpilot_io_t *endpoint, const char *path, int flags,
                    mode_t mode, bfpilot_io_file_t **out) {
  *out = NULL;
  if (!endpoint)
    return -EINVAL;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if (endpoint->ntfs_image) {
    if ((flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC | O_APPEND)))
      return -EROFS;
    struct bfntfs_entry entry;
    int rc = ntfs_resolve(endpoint, path, &entry);
    if (rc)
      return rc;
    if (entry.kind != BFNTFS_FILE)
      return entry.kind == BFNTFS_REPARSE ? -ELOOP : -EISDIR;
    if (entry.size > LLONG_MAX)
      return -EOVERFLOW;
    bfpilot_io_file_t *file = calloc(1, sizeof(*file));
    if (!file)
      return -ENOMEM;
    file->endpoint = endpoint;
    file->ntfs_id = entry.id;
    *out = file;
    return 0;
  }
#endif
#ifdef BFPILOT_ENABLE_NET_READ
  if (endpoint->network) {
    if ((flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC | O_APPEND)))
      return -ENOTSUP;
    const char *relative = network_relative(endpoint, path);
    if (!relative)
      return -EXDEV;
    bfpilot_io_file_t *file = calloc(1, sizeof(*file));
    if (!file)
      return -ENOMEM;
    file->endpoint = endpoint;
    file->fd = -1;
    int rc = bfpilot_net_stat(endpoint->network, relative, &file->network_stat);
    if (!rc && !S_ISREG(file->network_stat.st_mode))
      rc = -ENOTSUP;
    if (!rc) {
      file->network_path = strdup(relative);
      if (!file->network_path)
        rc = -ENOMEM;
    }
    if (rc) {
      free(file);
      return rc;
    }
    *out = file;
    return 0;
  }
#endif
  bfpilot_io_file_t *file = calloc(1, sizeof(*file));
  if (!file)
    return -ENOMEM;
  file->endpoint = endpoint;
  file->fd = -1;
  int rc = 0;
  if (endpoint->smb) {
    const char *relative;
    rc = remote_path(endpoint, path, &relative);
    if (!rc) {
      file->remote = smb2_open(endpoint->smb, relative, flags | O_NOFOLLOW);
      if (!file->remote) {
        int status = smb2_get_nterror(endpoint->smb);
        rc = status ? -nterror_to_errno(status) : -EIO;
      }
    }
  } else {
    file->fd = open(path, flags | O_NOFOLLOW, mode);
    if (file->fd < 0)
      rc = -errno;
  }
  if (!rc) {
    struct stat st;
    rc = bfpilot_io_fstat(file, &st);
    if (!rc && !S_ISREG(st.st_mode))
      rc = S_ISLNK(st.st_mode) ? -ELOOP : -ENOTSUP;
  }
  if (rc) {
    if (file->remote)
      smb2_close(endpoint->smb, file->remote);
    if (file->fd >= 0)
      close(file->fd);
    free(file);
    return rc;
  }
  *out = file;
  return 0;
}
#ifdef BFPILOT_ENABLE_NET_READ
/* Open a network file for reading with the attributes its folder listing just
   returned, saving the stat round trip bfpilot_io_open makes. The caller must
   confirm the file afterwards (bfpilot_io_fstat) to detect concurrent changes.
   Other endpoints fall back to bfpilot_io_open. */
int bfpilot_io_open_listed(bfpilot_io_t *endpoint, const char *path,
                           const struct stat *listed, bfpilot_io_file_t **out) {
  if (!out || !listed)
    return -EINVAL;
  *out = NULL;
  if (!endpoint || !network_endpoint(endpoint) || !S_ISREG(listed->st_mode))
    return bfpilot_io_open(endpoint, path, O_RDONLY, 0, out);
  const char *relative = network_relative(endpoint, path);
  if (!relative)
    return -EXDEV;
  bfpilot_io_file_t *file = calloc(1, sizeof(*file));
  if (!file)
    return -ENOMEM;
  file->endpoint = endpoint;
  file->fd = -1;
  file->network_stat = *listed;
  file->network_path = strdup(relative);
  if (!file->network_path) {
    free(file);
    return -ENOMEM;
  }
  *out = file;
  return 0;
}

int bfpilot_io_is_network(const bfpilot_io_t *endpoint) {
  return endpoint && network_endpoint(endpoint);
}

int bfpilot_io_download(bfpilot_io_file_t *file, bfpilot_net_write_t sink,
                        int (*cancelled)(void), void *context) {
  if (!file || !file->network_path || file->network_offset)
    return -EINVAL;
  int confirmed = 0;
  int rc = bfpilot_net_download(file->endpoint->network, file->network_path,
                                &file->network_stat, sink, cancelled, context, &confirmed);
  if (!rc) {
    file->network_offset = file->network_stat.st_size;
    file->network_confirmed = confirmed;
  }
  return rc;
}

int bfpilot_io_read_confirmed(const bfpilot_io_file_t *file) {
  return file && file->network_path && file->network_confirmed;
}
#endif

int bfpilot_io_local_fd(const bfpilot_io_file_t *file) {
  return file && !file->endpoint->smb && !file->endpoint->ntfs_image &&
                 !network_endpoint(file->endpoint) ? file->fd : -1;
}
ssize_t bfpilot_io_read(bfpilot_io_file_t *file, void *data, size_t size) {
  if (!file)
    return -EINVAL;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if (file->endpoint->ntfs_image) {
    ssize_t count = bfpilot_ntfs_read_entry(file->endpoint->prefix, file->ntfs_id,
                                            (uint64_t)file->ntfs_offset, data, size);
    if (count > 0)
      file->ntfs_offset += count;
    return count;
  }
#endif
#ifdef BFPILOT_ENABLE_NET_READ
  if (file->network_path) {
    const off_t start = file->network_offset;
    ssize_t count = bfpilot_net_read_guarded(file->endpoint->network,
        file->network_path, &file->network_stat, file->source_etag,
        file->network_offset, data, size);
    if (count > 0)
      file->network_offset += count;
    /* One response that delivered the whole file with the listed size (checked
       through Content-Range) and the listed modification time is a consistent
       snapshot; callers may skip their confirming stat. */
    /* The end-of-file probe returns 0 without a request and keeps the flag. */
    if (count != 0) {
      time_t modified = bfpilot_net_read_modified(file->endpoint->network);
      file->network_confirmed = count > 0 && start == 0 &&
          file->network_offset == file->network_stat.st_size && modified > 0 &&
          modified == file->network_stat.st_mtim.tv_sec;
    }
    return count;
  }
#endif
  if (file->queue) return file->queue->writing ? -EBADF : smb_queue_read(file->queue, data, size);
  if (file->remote) {
    uint32_t maximum = smb2_get_max_read_size(file->endpoint->smb);
    if (!maximum)
      return -EIO;
    uint32_t count = size > maximum ? maximum : (uint32_t)size;
    return smb2_read(file->endpoint->smb, file->remote, data, count);
  }
  ssize_t n;
  do {
    n = read(file->fd, data, size);
  } while (n < 0 && errno == EINTR);
  return n < 0 ? -errno : n;
}
ssize_t bfpilot_io_write(bfpilot_io_file_t *file, const void *data,
                         size_t size) {
  if (!file)
    return -EINVAL;
  if (file->endpoint->ntfs_image)
    return -EROFS;
  if (network_endpoint(file->endpoint))
    return -ENOTSUP;
  if (file->queue) return file->queue->writing ? smb_queue_write(file->queue, data, size) : -EBADF;
  if (file->remote) {
    uint32_t maximum = smb2_get_max_write_size(file->endpoint->smb);
    if (!maximum)
      return -EIO;
    uint32_t count = size > maximum ? maximum : (uint32_t)size;
    return smb2_write(file->endpoint->smb, file->remote, data, count);
  }
  ssize_t n;
  do {
    n = write(file->fd, data, size);
  } while (n < 0 && errno == EINTR);
  return n < 0 ? -errno : n;
}
int bfpilot_io_fstat(bfpilot_io_file_t *file, struct stat *out) {
  if (!file || !out)
    return -EINVAL;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if (file->endpoint->ntfs_image) {
    struct bfntfs_entry entry;
    int rc = bfpilot_ntfs_stat_entry(file->endpoint->prefix, file->ntfs_id, &entry);
    return rc ? rc : ntfs_stat(file->endpoint, &entry, out);
  }
#endif
#ifdef BFPILOT_ENABLE_NET_READ
  if (file->network_path)
    return bfpilot_net_stat(file->endpoint->network, file->network_path, out);
#endif
  if (file->queue && file->queue->writing) {
    int rc = smb_queue_drain(file->queue);
    if (rc) return rc;
  }
  if (file->remote) {
    struct smb2_stat_64 st;
    int rc = smb2_fstat(file->endpoint->smb, file->remote, &st);
    return rc ? rc : convert_stat(file->endpoint, &st, out);
  }
  return fstat(file->fd, out) == 0 ? 0 : -errno;
}
#if defined(BFPILOT_ENABLE_NET_READ) || defined(BFPILOT_ENABLE_NTFS_IMAGE)
int bfpilot_io_source_fstat(bfpilot_io_file_t *file, struct stat *out,
                            uint64_t *identity) {
  if (!file || !identity)
    return -EINVAL;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if (file->endpoint->ntfs_image) {
    int rc = bfpilot_io_fstat(file, out);
    if (!rc) *identity = file->ntfs_id;
    return rc;
  }
#endif
#ifdef BFPILOT_ENABLE_NET_READ
  if (file->network_path) {
    char etag[BFPILOT_NET_ETAG_MAX];
    int rc = bfpilot_net_source_stat(file->endpoint->network, file->network_path,
                                    out, identity, etag);
    if (!rc && file->source_etag[0] && strcmp(file->source_etag, etag))
      rc = -ESTALE;
    if (!rc)
      strcpy(file->source_etag, etag);
    return rc;
  }
#endif
  int rc = bfpilot_io_fstat(file, out);
  if (!rc) *identity = (uint64_t)out->st_ino;
  return rc;
}
#endif
int bfpilot_io_sync(bfpilot_io_file_t *file) {
  if (!file)
    return -EINVAL;
  if (file->endpoint->ntfs_image)
    return -EROFS;
  if (network_endpoint(file->endpoint))
    return -ENOTSUP;
  if (file->queue) {
    int rc = smb_queue_drain(file->queue);
    if (rc) return rc;
  }
  return file->remote           ? smb2_fsync(file->endpoint->smb, file->remote)
         : fsync(file->fd) == 0 ? 0
                                : -errno;
}
int bfpilot_io_chmod_file(bfpilot_io_file_t *file,mode_t mode) {
  if(!file)return -EINVAL;
  if (file->endpoint->ntfs_image)
    return -EROFS;
  if(network_endpoint(file->endpoint))return -ENOTSUP;
  // SMB permissions are server ACLs, not synthetic Unix mode bits.
  if(file->remote)return 0;
  return fchmod(file->fd,mode)==0?0:-errno;
}
int bfpilot_io_close(bfpilot_io_file_t *file) {
  if (!file)
    return -EINVAL;
  if (file->endpoint->ntfs_image) {
    free(file);
    return 0;
  }
#ifdef BFPILOT_ENABLE_NET_READ
  if (file->network_path) {
    free(file->network_path);
    free(file);
    return 0;
  }
#endif
  int queued = file->queue ? smb_queue_close(file->queue) : 0;
  int rc = file->remote ? smb2_close(file->endpoint->smb, file->remote)
           : close(file->fd) == 0 ? 0
                                  : -errno;
  free(file);
  return queued ? queued : rc;
}
int bfpilot_io_mkdir(bfpilot_io_t *endpoint, const char *path, mode_t mode) {
  if (!endpoint)
    return -EINVAL;
  if (endpoint->ntfs_image)
    return -EROFS;
#ifdef BFPILOT_ENABLE_NET_READ
  if (network_endpoint(endpoint)) {
    const char *relative = network_relative(endpoint, path);
    return relative ? bfpilot_net_mkdir(endpoint->network, relative) : -EXDEV;
  }
#endif
  if (!endpoint->smb)
    return mkdir(path, mode) == 0 ? 0 : -errno;
  const char *relative;
  int rc = remote_path(endpoint, path, &relative);
  return rc ? rc : smb2_mkdir(endpoint->smb, relative);
}

#ifdef BFPILOT_ENABLE_NET_READ
int bfpilot_io_remove_staged_collection(bfpilot_io_t *endpoint, const char *path) {
  if (!network_endpoint(endpoint))
    return -ENOTSUP;
  const char *relative = network_relative(endpoint, path);
  return relative ? bfpilot_net_remove_staged_collection(endpoint->network, relative) : -EXDEV;
}

int bfpilot_io_dav_lock_holder(bfpilot_io_t *endpoint, const char *path, bfpilot_dav_lock_t *lock) {
  const char *relative = network_relative(endpoint, path);
  return relative ? bfpilot_net_dav_lock_holder(endpoint->network, relative, lock) : -EXDEV;
}

int bfpilot_io_dav_stage_locked(bfpilot_io_t *endpoint, const char *from, const char *to,
                               bfpilot_dav_lock_t *lock) {
  const char *source = network_relative(endpoint, from);
  const char *destination = network_relative(endpoint, to);
  return source && destination
           ? bfpilot_net_dav_stage_locked(endpoint->network, source, destination, lock) : -EXDEV;
}

int bfpilot_io_dav_remove_locked(bfpilot_io_t *endpoint, const char *path, int directory,
                                bfpilot_dav_lock_t *lock) {
  const char *relative = network_relative(endpoint, path);
  return relative ? bfpilot_net_dav_remove_locked(endpoint->network, relative, directory, lock) : -EXDEV;
}

int bfpilot_io_dav_unlock_holder(bfpilot_io_t *endpoint, bfpilot_dav_lock_t *lock) {
  return network_endpoint(endpoint) ? bfpilot_net_dav_unlock_holder(endpoint->network, lock) : -ENOTSUP;
}

int bfpilot_io_dav_copy_file(bfpilot_io_file_t *file, bfpilot_io_t *destination,
                             const char *path) {
  if (!file->network_path || strcmp(file->endpoint->prefix, destination->prefix))
    return -ENOTSUP;
  const char *relative = network_relative(destination, path);
  return relative ? bfpilot_net_dav_copy_file(file->endpoint->network, file->network_path,
                                               file->source_etag, destination->network, relative)
                  : -EXDEV;
}

int bfpilot_io_dav_source_etag(bfpilot_io_file_t *file, char etag[BFPILOT_NET_ETAG_MAX]) {
  if (!file || !file->source_etag[0])
    return -ENOTSUP;
  strcpy(etag, file->source_etag);
  return 0;
}

int bfpilot_io_dav_remove_version(bfpilot_io_t *endpoint, const char *path,
                                  const char *etag) {
  if (!bfpilot_io_can_create_file(endpoint))
    return -ENOTSUP;
  const char *relative = network_relative(endpoint, path);
  return relative ? bfpilot_net_dav_unlink_version(endpoint->network, relative, etag)
                  : -EXDEV;
}

int bfpilot_io_dav_file_version(bfpilot_io_t *endpoint, const char *path,
                                char version[17], char etag[BFPILOT_NET_ETAG_MAX]) {
  if (!bfpilot_io_can_create_file(endpoint))
    return -ENOTSUP;
  const char *relative = network_relative(endpoint, path);
  if (!relative || !*relative)
    return -EINVAL;
  struct stat st;
  uint64_t identity;
  int rc = bfpilot_net_source_stat(endpoint->network, relative, &st, &identity, etag);
  if (rc)
    return rc == -ESTALE ? -ENOTSUP : rc;
  if (!etag[0])
    return -ENOTSUP;
  snprintf(version, 17, "%016llx", (unsigned long long)identity);
  return 0;
}

int bfpilot_io_dav_move_version(bfpilot_io_t *endpoint, const char *source,
                                const char *destination, const char *etag) {
  if (!bfpilot_io_can_create_file(endpoint))
    return -ENOTSUP;
  const char *from = network_relative(endpoint, source);
  const char *to = network_relative(endpoint, destination);
  return from && to ? bfpilot_net_dav_move_version(endpoint->network, from, to, etag)
                    : -EXDEV;
}
#endif

#ifdef BFPILOT_ENABLE_NET_READ
int bfpilot_io_ftp_check_tree_path(bfpilot_io_t *endpoint, const char *path,
                                     int (*cancelled)(void)) {
  if (!network_endpoint(endpoint)) return -ENOTSUP;
  const char *relative = network_relative(endpoint, path);
  return relative ? bfpilot_net_ftp_check_tree_path(endpoint->network, relative, cancelled) : -EXDEV;
}
#endif

int bfpilot_io_remove(bfpilot_io_t *endpoint, const char *path, int directory) {
  if (!endpoint)
    return -EINVAL;
  if (endpoint->ntfs_image)
    return -EROFS;
#ifdef BFPILOT_ENABLE_NET_READ
  if (network_endpoint(endpoint)) {
    const char *relative = network_relative(endpoint, path);
    if (!relative)
      return -EXDEV;
    return directory ? bfpilot_net_ftp_delete_entry(endpoint->network, relative, 1) :
                       bfpilot_net_unlink(endpoint->network, relative);
  }
#endif
  if (!endpoint->smb)
    return (directory ? rmdir(path) : unlink(path)) == 0 ? 0 : -errno;
  const char *relative;
  int rc = remote_path(endpoint, path, &relative);
  if (rc)
    return rc;
  if (!relative[0])
    return -EPERM;
  return directory ? smb2_rmdir(endpoint->smb, relative)
                   : smb2_unlink(endpoint->smb, relative);
}
int bfpilot_io_rename(bfpilot_io_t *endpoint, const char *source,
                      const char *destination, int replace) {
  if (!endpoint)
    return -EINVAL;
  if (endpoint->ntfs_image)
    return -EROFS;
#ifdef BFPILOT_ENABLE_NET_READ
  if (network_endpoint(endpoint)) {
    const char *from = network_relative(endpoint, source);
    const char *to = network_relative(endpoint, destination);
    return from && to ? bfpilot_net_rename(endpoint->network, from, to, replace) : -EXDEV;
  }
#endif
  if (!endpoint->smb) {
    if (!replace) {
      struct stat st;
      if (lstat(destination, &st) == 0)
        return -EEXIST;
      if (errno != ENOENT)
        return -errno;
    }
    return rename(source, destination) == 0 ? 0 : -errno;
  }
  const char *oldpath, *newpath;
  int rc = remote_path(endpoint, source, &oldpath);
  if (!rc)
    rc = remote_path(endpoint, destination, &newpath);
  if (rc)
    return rc;
  if (!*oldpath || !*newpath)
    return -EPERM;
  return replace ? smb2_rename_replace(endpoint->smb, oldpath, newpath)
                 : smb2_rename(endpoint->smb, oldpath, newpath);
}

#if defined(BFPILOT_ENABLE_NET_READ) || defined(BFPILOT_ENABLE_NTFS_IMAGE)
static int snapshot_row(bfpilot_io_dir_t *dir, const char *name, size_t length,
                         const struct stat *metadata) {
  if (!length || length >= sizeof(dir->rows[0].name) || memchr(name, '/', length))
    return -ENAMETOOLONG;
  if (dir->row_count == 100000)
    return -E2BIG;
  if (dir->row_count == dir->row_capacity) {
    size_t next = dir->row_capacity ? dir->row_capacity * 2 : 32;
    if (next > 100000)
      next = 100000;
    struct snapshot_row *rows = realloc(dir->rows, next * sizeof(*rows));
    if (!rows)
      return -ENOMEM;
    dir->rows = rows;
    dir->row_capacity = next;
  }
  struct snapshot_row *row = &dir->rows[dir->row_count++];
  row->metadata = *metadata;
  memcpy(row->name, name, length);
  row->name[length] = 0;
  return 0;
}
#endif

#ifdef BFPILOT_ENABLE_NET_READ
static int network_row(const char *name, const struct stat *metadata, void *context) {
  return snapshot_row(context, name, strlen(name), metadata);
}
#endif

#ifdef BFPILOT_ENABLE_NTFS_IMAGE
struct ntfs_listing {
  bfpilot_io_dir_t *directory;
  int error;
};

static int ntfs_row(void *context, const char *name, size_t length,
                     const struct bfntfs_entry *entry) {
  struct ntfs_listing *list = context;
  struct stat metadata;
  int rc = (length == 1 && name[0] == '.') ||
           (length == 2 && name[0] == '.' && name[1] == '.') ||
           memchr(name, 0, length) ? -EBADMSG : 0;
  for (size_t i = 0; !rc && i < length; ++i)
    if ((unsigned char)name[i] < 0x20 || name[i] == 0x7f)
      rc = -EBADMSG;
  if (!rc)
    rc = ntfs_stat(list->directory->endpoint, entry, &metadata);
  if (!rc)
    rc = snapshot_row(list->directory, name, length, &metadata);
  list->error = rc;
  return rc != 0;
}
#endif

int bfpilot_io_opendir(bfpilot_io_t *endpoint, const char *path,
                       bfpilot_io_dir_t **out) {
  *out = NULL;
  if (!endpoint)
    return -EINVAL;
  struct stat before;
  int rc = bfpilot_io_lstat(endpoint, path, &before);
  if (rc)
    return rc;
  if (!S_ISDIR(before.st_mode))
    return -ENOTDIR;
  bfpilot_io_dir_t *dir = calloc(1, sizeof(*dir));
  if (!dir)
    return -ENOMEM;
  dir->endpoint = endpoint;
#if defined(BFPILOT_ENABLE_NET_READ) || defined(BFPILOT_ENABLE_NTFS_IMAGE)
  if (endpoint->ntfs_image || network_endpoint(endpoint)) {
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
    if (endpoint->ntfs_image) {
      struct bfntfs_entry entry;
      struct ntfs_listing snapshot = {.directory = dir};
      rc = ntfs_resolve(endpoint, path, &entry);
      if (!rc) {
        dir->ntfs_id = entry.id;
        rc = bfpilot_ntfs_list_entries(endpoint->prefix, entry.id, ntfs_row, &snapshot);
      }
      if (rc == -ECANCELED && snapshot.error)
        rc = snapshot.error;
    }
#endif
#ifdef BFPILOT_ENABLE_NET_READ
    if (network_endpoint(endpoint)) {
      const char *relative = network_relative(endpoint, path);
      rc = relative ? bfpilot_net_list(endpoint->network, relative, network_row, dir) : -EXDEV;
      dir->partial = bfpilot_net_list_partial(endpoint->network);
    }
#endif
    if (rc) {
      free(dir->rows);
      free(dir);
      return rc;
    }
    *out = dir;
    return 0;
  }
#endif
  if (endpoint->smb) {
    const char *relative;
    rc = remote_path(endpoint, path, &relative);
    if (!rc) {
      dir->remote = smb2_opendir(endpoint->smb, relative);
      if (!dir->remote) {
        int status = smb2_get_nterror(endpoint->smb);
        rc = status ? -nterror_to_errno(status) : -EIO;
      }
    }
  } else {
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0)
      rc = -errno;
    if (!rc) {
      struct stat actual;
      if (fstat(fd, &actual) != 0)
        rc = -errno;
      else if (actual.st_dev != before.st_dev || actual.st_ino != before.st_ino)
        rc = -EAGAIN;
    }
    if (!rc) {
      dir->local = fdopendir(fd);
      if (!dir->local)
        rc = -errno;
    }
    if (rc && fd >= 0)
      close(fd);
  }
  if (rc) {
    free(dir);
    return rc;
  }
  *out = dir;
  return 0;
}
int bfpilot_io_dir_partial(const bfpilot_io_dir_t *dir) {
  return dir && dir->partial;
}
int bfpilot_io_readdir(bfpilot_io_dir_t *dir, char *name, size_t capacity,
                       struct stat *st) {
  if (!dir || !name || !capacity || !st)
    return -EINVAL;
#if defined(BFPILOT_ENABLE_NET_READ) || defined(BFPILOT_ENABLE_NTFS_IMAGE)
  if (dir->endpoint->ntfs_image || network_endpoint(dir->endpoint)) {
    if (dir->count == dir->row_count)
      return 0;
    const struct snapshot_row *row = &dir->rows[dir->count];
    size_t length = strlen(row->name);
    if (length >= capacity)
      return -ENAMETOOLONG;
    memcpy(name, row->name, length + 1);
    *st = row->metadata;
    ++dir->count;
    return 1;
  }
#endif
  for (;;) {
    const char *value;
    struct smb2dirent *remote = NULL;
    struct dirent *local = NULL;
    if (dir->remote) {
      remote = smb2_readdir(dir->endpoint->smb, dir->remote);
      if (!remote)
        return 0;
      value = remote->name;
    } else {
      errno = 0;
      local = readdir(dir->local);
      if (!local)
        return errno ? -errno : 0;
      value = local->d_name;
    }
    if (!strcmp(value, ".") || !strcmp(value, ".."))
      continue;
    size_t length = strlen(value);
    if (!length || length >= capacity || strchr(value, '/') ||
        (dir->remote && strchr(value, '\\')))
      return -ENAMETOOLONG;
    if (++dir->count > 100000)
      return -E2BIG;
    int rc = remote ? convert_stat(dir->endpoint, &remote->st, st)
             : bfpilot_fs_fstatat(dirfd(dir->local), value, st,
                                  AT_SYMLINK_NOFOLLOW) == 0
                 ? 0
                 : -errno;
    if (rc)
      return rc;
    memcpy(name, value, length + 1);
    return 1;
  }
}
int bfpilot_io_closedir(bfpilot_io_dir_t *dir) {
  if (!dir)
    return -EINVAL;
#if defined(BFPILOT_ENABLE_NET_READ) || defined(BFPILOT_ENABLE_NTFS_IMAGE)
  if (dir->endpoint->ntfs_image || network_endpoint(dir->endpoint)) {
    int rc = 0;
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
    if (dir->endpoint->ntfs_image) {
      struct bfntfs_entry entry;
      rc = bfpilot_ntfs_stat_entry(dir->endpoint->prefix, dir->ntfs_id, &entry);
    }
#endif
    free(dir->rows);
    free(dir);
    return rc;
  }
#endif
  int rc = 0;
  if (dir->remote)
    smb2_closedir(dir->endpoint->smb, dir->remote);
  else if (closedir(dir->local) != 0)
    rc = -errno;
  free(dir);
  return rc;
}
