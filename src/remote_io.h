#ifndef BFPILOT_REMOTE_IO_H
#define BFPILOT_REMOTE_IO_H
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>
typedef struct bfpilot_io bfpilot_io_t;
typedef struct bfpilot_io_file bfpilot_io_file_t;
typedef struct bfpilot_io_dir bfpilot_io_dir_t;
/* One worker owns each endpoint and its handles. All failures are -errno. */
int bfpilot_io_endpoint(const char *path, bfpilot_io_t **out);
int bfpilot_io_virtual_path(const char *path);
int bfpilot_io_validate_virtual_path(const char *path);
int bfpilot_io_network_path(const char *path);
#ifdef BFPILOT_ENABLE_NET_READ
#include "net_io.h"
int bfpilot_io_network_endpoint(const char *root, const bfpilot_net_config_t *,
                               bfpilot_io_t **out);
#endif
void bfpilot_io_end(bfpilot_io_t *endpoint);
int bfpilot_io_remote(const bfpilot_io_t *endpoint);
const char *bfpilot_io_root(const bfpilot_io_t *endpoint);
typedef struct bfpilot_io_space {
  uint64_t total, free_bytes, available;
} bfpilot_io_space_t;
/* Report server/user-available capacity; unsupported queries remain errors. */
int bfpilot_io_space(bfpilot_io_t *, const char *, bfpilot_io_space_t *);
int bfpilot_io_mkdirs(bfpilot_io_t *, const char *, mode_t);
#ifdef BFPILOT_ENABLE_NET_READ
int bfpilot_io_can_create_file(const bfpilot_io_t *);
int bfpilot_io_is_ftp(const bfpilot_io_t *);
/* A copy worker owns both endpoints for its lifetime. */
void bfpilot_io_enable_ftp_relay(bfpilot_io_t *destination, const bfpilot_io_t *source);
int bfpilot_io_ftp_readback(bfpilot_io_t *, const char *, off_t,
                            void (*sink)(void *, const void *, size_t), int (*cancelled)(void), void *);
int bfpilot_io_ftp_rename_approved(bfpilot_io_t *, const char *, const char *,
                                    int overwrite, int (*cancelled)(void));
int bfpilot_io_ftp_text_get(bfpilot_io_t *, const char *, size_t, char **, size_t *, uint64_t *);
int bfpilot_io_ftp_text_put(bfpilot_io_t *, const char *, const char *, size_t,
                            const char *, size_t, int (*cancelled)(void), uint64_t *, char *, size_t);
int bfpilot_io_ftp_check_tree_path(bfpilot_io_t *, const char *, int (*cancelled)(void));
int bfpilot_io_store_named_ftp(bfpilot_io_t *, const char *, off_t,
                               ssize_t (*read)(void *, size_t, void *),
                               int (*cancelled)(void *), int (*remember)(void *, const char *),
                               int (*ready)(void *), int overwrite, void *, char *, size_t);
/* FTP writes to an unused member of a caller-owned staging directory. */
int bfpilot_io_store_ftp_member(bfpilot_io_t *, const char *stage, const char *path,
                                 off_t, ssize_t (*read)(void *, size_t, void *),
                                 int (*cancelled)(void *), void *);
int bfpilot_io_store_new(bfpilot_io_t *, const char *, off_t,
                        ssize_t (*read)(void *, size_t, void *),
                        int (*cancelled)(void *), void *);
int bfpilot_io_store_unique_ftp(bfpilot_io_t *, const char *, off_t,
                               ssize_t (*read)(void *, size_t, void *),
                               int (*cancelled)(void *), void *, char *, size_t);
int bfpilot_io_remove_staged_collection(bfpilot_io_t *, const char *);
int bfpilot_io_dav_lock_holder(bfpilot_io_t *, const char *, bfpilot_dav_lock_t *);
int bfpilot_io_dav_stage_locked(bfpilot_io_t *, const char *, const char *, bfpilot_dav_lock_t *);
int bfpilot_io_dav_remove_locked(bfpilot_io_t *, const char *, int directory, bfpilot_dav_lock_t *);
int bfpilot_io_dav_unlock_holder(bfpilot_io_t *, bfpilot_dav_lock_t *);
int bfpilot_io_dav_copy_file(bfpilot_io_file_t *, bfpilot_io_t *, const char *);
int bfpilot_io_dav_source_etag(bfpilot_io_file_t *, char [BFPILOT_NET_ETAG_MAX]);
int bfpilot_io_dav_remove_version(bfpilot_io_t *, const char *, const char *);
int bfpilot_io_dav_file_version(bfpilot_io_t *, const char *, char [17],
                                char [BFPILOT_NET_ETAG_MAX]);
int bfpilot_io_dav_move_version(bfpilot_io_t *, const char *, const char *, const char *);
int bfpilot_io_dav_text_get(bfpilot_io_t *, const char *, size_t,
                            char **, size_t *, bfpilot_dav_text_version_t *);
int bfpilot_io_dav_text_put(bfpilot_io_t *, const char *, const char *, size_t,
                            const bfpilot_dav_text_version_t *,
                            bfpilot_dav_text_version_t *);
#endif
int bfpilot_io_lstat(bfpilot_io_t *, const char *, struct stat *);
int bfpilot_io_open(bfpilot_io_t *, const char *, int flags, mode_t,
                    bfpilot_io_file_t **);
#ifdef BFPILOT_ENABLE_NET_READ
int bfpilot_io_open_listed(bfpilot_io_t *, const char *, const struct stat *listed,
                           bfpilot_io_file_t **);
int bfpilot_io_is_network(const bfpilot_io_t *);
int bfpilot_io_read_confirmed(const bfpilot_io_file_t *);
/* Stream an opened network file in one request (see bfpilot_net_download). */
int bfpilot_io_download(bfpilot_io_file_t *, bfpilot_net_write_t, int (*cancelled)(void), void *);
#endif
/* Optional for sequential SMB transfers. Others ignore these. Written data is
 * confirmed by bfpilot_io_sync or bfpilot_io_close. */
void bfpilot_io_read_ahead(bfpilot_io_file_t *, off_t end);
void bfpilot_io_write_behind(bfpilot_io_file_t *);
/* The descriptor of a file on the console, or -1. */
int bfpilot_io_local_fd(const bfpilot_io_file_t *);
ssize_t bfpilot_io_read(bfpilot_io_file_t *, void *, size_t);
ssize_t bfpilot_io_write(bfpilot_io_file_t *, const void *, size_t);
int bfpilot_io_seek(bfpilot_io_file_t *, off_t offset);
int bfpilot_io_fstat(bfpilot_io_file_t *, struct stat *);
#if defined(BFPILOT_ENABLE_NET_READ) || defined(BFPILOT_ENABLE_NTFS_IMAGE)
int bfpilot_io_source_fstat(bfpilot_io_file_t *, struct stat *, uint64_t *);
#else
static inline int bfpilot_io_source_fstat(bfpilot_io_file_t *file,
                                          struct stat *st, uint64_t *identity) {
  int rc = bfpilot_io_fstat(file, st);
  if (!rc) *identity = (uint64_t)st->st_ino;
  return rc;
}
#endif
int bfpilot_io_sync(bfpilot_io_file_t *);
int bfpilot_io_chmod_file(bfpilot_io_file_t *,mode_t);
int bfpilot_io_close(bfpilot_io_file_t *);
int bfpilot_io_mkdir(bfpilot_io_t *, const char *, mode_t);
int bfpilot_io_remove(bfpilot_io_t *, const char *, int directory);
int bfpilot_io_rename(bfpilot_io_t *, const char *, const char *, int replace);
int bfpilot_io_opendir(bfpilot_io_t *, const char *, bfpilot_io_dir_t **);
/* 1 for a child, 0 for end, negative errno for failure. Never returns . or ...
 */
/* The server left something out of this list (see bfpilot_net_list_partial). */
int bfpilot_io_dir_partial(const bfpilot_io_dir_t *);
int bfpilot_io_readdir(bfpilot_io_dir_t *, char *name, size_t, struct stat *);
int bfpilot_io_closedir(bfpilot_io_dir_t *);
int bfpilot_io_walk(bfpilot_io_t *, const char *root, int postorder,
                    int (*entry)(const char *, const char *,
                                 const struct stat *, void *),
                    int (*cancelled)(void *), void *context);
#endif
