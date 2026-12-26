#ifndef BFPILOT_NET_IO_H
#define BFPILOT_NET_IO_H

#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>

typedef enum {
  BFPILOT_NET_FTP,
  BFPILOT_NET_WEBDAV
} bfpilot_net_protocol_t;

typedef struct {
  bfpilot_net_protocol_t protocol;
  const char *server;
  const char *base;
  const char *user;
  const char *password;
} bfpilot_net_config_t;

typedef struct bfpilot_net bfpilot_net_t;
#define BFPILOT_NET_ETAG_MAX 256
#define BFPILOT_COLLECTION_STAGE_PREFIX ".bfpilot-copy-"
#define BFPILOT_COLLECTION_STAGE_NONCE_BYTES 16
typedef int (*bfpilot_net_entry_t)(const char *, const struct stat *, void *);
typedef ssize_t (*bfpilot_net_source_t)(void *, size_t, void *);

/* Each caller owns its endpoint. Paths are relative to its configured root. */
int bfpilot_net_open(const bfpilot_net_config_t *, bfpilot_net_t **);
void bfpilot_net_close(bfpilot_net_t *);
int bfpilot_net_can_create_file(const bfpilot_net_t *);
int bfpilot_net_is_ftp(const bfpilot_net_t *);
void bfpilot_net_enable_ftp_relay(bfpilot_net_t *);
typedef void (*bfpilot_net_sink_t)(void *, const void *, size_t);
int bfpilot_net_ftp_readback(bfpilot_net_t *, const char *, off_t,
                             bfpilot_net_sink_t, int (*cancelled)(void), void *);
int bfpilot_net_list(bfpilot_net_t *, const char *, bfpilot_net_entry_t, void *);
/* True when the server named an item in the latest list without its details,
   or said that the list was cut. Such a folder can be shown, but it must not
   be copied as complete or removed after a move. */
int bfpilot_net_list_partial(const bfpilot_net_t *);
int bfpilot_net_stat(bfpilot_net_t *, const char *, struct stat *);
int bfpilot_net_source_stat(bfpilot_net_t *, const char *, struct stat *,
                             uint64_t *, char [BFPILOT_NET_ETAG_MAX]);
int bfpilot_net_space(bfpilot_net_t *, const char *, uint64_t *used,
                     uint64_t *available);
ssize_t bfpilot_net_read(bfpilot_net_t *, const char *, const struct stat *,
                        off_t, void *, size_t);
/* Sink for bfpilot_net_download; a nonzero -errno return stops the transfer. */
typedef int (*bfpilot_net_write_t)(void *, const void *, size_t);
/* Stream a whole regular file in one request. The byte count must equal
   expected->st_size (-ESTALE otherwise). *confirmed is set when the response
   also proves the listed modification time (WebDAV Last-Modified). */
int bfpilot_net_download(bfpilot_net_t *, const char *, const struct stat *expected,
                         bfpilot_net_write_t, int (*cancelled)(void), void *, int *confirmed);
/* Last-Modified time reported by the latest successful WebDAV read, or 0. */
time_t bfpilot_net_read_modified(const bfpilot_net_t *);
ssize_t bfpilot_net_read_guarded(bfpilot_net_t *, const char *, const struct stat *,
                                 const char *, off_t, void *, size_t);
int bfpilot_net_mkdir(bfpilot_net_t *, const char *);
int bfpilot_net_unlink(bfpilot_net_t *, const char *);
int bfpilot_net_ftp_check_tree_path(bfpilot_net_t *, const char *, int (*cancelled)(void));
int bfpilot_net_ftp_delete_entry(bfpilot_net_t *, const char *, int directory);
int bfpilot_net_dav_unlink_version(bfpilot_net_t *, const char *, const char *etag);
/* Internal cleanup for an exclusively created, job-owned collection. */
int bfpilot_net_remove_staged_collection(bfpilot_net_t *, const char *);
typedef struct bfpilot_dav_lock {
  char path[1024];
  char token[256];
  int64_t refresh_at;
} bfpilot_dav_lock_t;
int bfpilot_net_dav_lock_holder(bfpilot_net_t *, const char *, bfpilot_dav_lock_t *);
int bfpilot_net_dav_stage_locked(bfpilot_net_t *, const char *, const char *, bfpilot_dav_lock_t *);
int bfpilot_net_dav_remove_locked(bfpilot_net_t *, const char *, int directory, bfpilot_dav_lock_t *);
int bfpilot_net_dav_unlock_holder(bfpilot_net_t *, bfpilot_dav_lock_t *);
int bfpilot_net_rename(bfpilot_net_t *, const char *, const char *, int replace);
/* FTP RNTO may replace the target. Call only for an explicitly approved operation. */
int bfpilot_net_ftp_rename_approved(bfpilot_net_t *, const char *, const char *,
                                     int overwrite, int (*cancelled)(void));
int bfpilot_net_ftp_text_get(bfpilot_net_t *, const char *, size_t, char **, size_t *, uint64_t *);
int bfpilot_net_ftp_text_put(bfpilot_net_t *, const char *, const char *, size_t,
                             const char *expected, size_t expected_size, int (*cancelled)(void),
                             uint64_t *, char *stage, size_t capacity);
int bfpilot_net_dav_move_version(bfpilot_net_t *, const char *, const char *, const char *);
int bfpilot_net_dav_copy_file(bfpilot_net_t *source, const char *from, const char *etag,
                               bfpilot_net_t *destination, const char *to);
/* The source returns bytes read or -errno. Create-only is available on WebDAV. */
int bfpilot_net_store(bfpilot_net_t *, const char *, off_t, int create_only,
                      bfpilot_net_source_t, int (*cancelled)(void *), void *);
/* Publish from an owned FTP staging directory after explicit overwrite approval.
 * The optional ready callback checks the source before publication.
 * An unconfirmed result can retain the staging directory named in staged. */
int bfpilot_net_store_named_ftp(bfpilot_net_t *, const char *path, off_t,
                                bfpilot_net_source_t, int (*cancelled)(void *),
                                int (*remember)(void *, const char *),
                                int (*ready)(void *), int overwrite, void *,
                                char *staged, size_t capacity);
#define BFPILOT_FTP_STORED_MAX 320
int bfpilot_net_can_store_unique_ftp(void);
/* Return the path relative to the chosen directory, or the retained folder
 * on uncertain failure. Transfer and cleanup stay inside the fresh folder. */
int bfpilot_net_store_unique_ftp(bfpilot_net_t *, const char *directory, off_t,
                                 bfpilot_net_source_t, int (*cancelled)(void *),
                                 void *, char *stored, size_t capacity);

typedef struct {
  char etag[BFPILOT_NET_ETAG_MAX];
  uint64_t scope;
} bfpilot_dav_text_version_t;

/* Return bytes and the strong validator of that GET representation, if present. */
int bfpilot_net_dav_text_get(bfpilot_net_t *, const char *, size_t limit,
                             char **, size_t *, bfpilot_dav_text_version_t *);
/* A missing prior version is create-only. A missing new tag means reload. */
int bfpilot_net_dav_text_put(bfpilot_net_t *, const char *, const char *, size_t,
                             const bfpilot_dav_text_version_t *,
                             bfpilot_dav_text_version_t *);

#endif
