#ifndef BFPILOT_NTFS_IMAGE_H
#define BFPILOT_NTFS_IMAGE_H

#include "ntfs_slate.h"

#include <sys/types.h>

struct bfpilot_ntfs_image;
#define BFPILOT_NTFS_GENERATION_LENGTH 32

/* Open an explicitly supplied absolute path to a regular image read-only.
 * Sector size is the image's logical sector size. Partition 0 opens a bare
 * volume. Positive partition numbers select a primary MBR or GPT slot.
 * An image owns one descriptor and one scratch buffer. Serialize its calls
 * and do not call back into the same image from a list callback. Entry IDs
 * are scoped to that image. Except for open/close, a changed or removed
 * image returns -ESTALE. Other failures are negative errno values. */
int bfpilot_ntfs_image_open(const char *path, unsigned sector, unsigned partition,
                           struct bfpilot_ntfs_image **out);
/* A USB drive's device name, such as /dev/da0. It opens like an image, with
 * its own sector size. Write access requires an explicit live session. */
int bfpilot_ntfs_drive_enable(struct bfpilot_ntfs_image *, unsigned partition, uint32_t *stage);
int bfpilot_ntfs_drive_writable(const struct bfpilot_ntfs_image *);
int bfpilot_ntfs_drive_path(const char *path);
int bfpilot_ntfs_drive_open(const char *path, unsigned *sector, struct bfpilot_ntfs_image **out);
int bfpilot_ntfs_probe_slot(struct bfpilot_ntfs_image *, unsigned sector, unsigned partition,
                            struct bfntfs_info *info);
void bfpilot_ntfs_image_close(struct bfpilot_ntfs_image *image);

/* Recheck descriptor and path identity without reading volume metadata. */
int bfpilot_ntfs_image_check(struct bfpilot_ntfs_image *image);
/* Open a separate shared lock descriptor for an operation's full lifetime.
 * On filesystems without advisory locks, read-only access returns *fd == -1. */
int bfpilot_ntfs_image_read_lease(struct bfpilot_ntfs_image *image, int *fd);

/* Stable across independent readers of the same unchanged configured image.
 * Refuses an image whose descriptor or path no longer matches. */
int bfpilot_ntfs_image_generation(struct bfpilot_ntfs_image *image,
                                 char out[BFPILOT_NTFS_GENERATION_LENGTH + 1]);

/* With scan_free unset, free_bytes is zero. Scanning reads the volume bitmap. */
int bfpilot_ntfs_image_info(struct bfpilot_ntfs_image *image, int scan_free,
                           struct bfntfs_info *out);
int bfpilot_ntfs_image_list(struct bfpilot_ntfs_image *image, uint64_t parent,
                           bfntfs_visit visit, void *context);
int bfpilot_ntfs_image_lookup(struct bfpilot_ntfs_image *image, uint64_t parent,
                             const char *name, size_t length, struct bfntfs_entry *out);
int bfpilot_ntfs_image_stat(struct bfpilot_ntfs_image *image, uint64_t id,
                           struct bfntfs_entry *out);

/* Require exclusive advisory ownership of the same named regular image.
 * Run the optional check under the lock before the first write. Existing
 * read handles become stale as soon as the image is modified. */
typedef int (*bfpilot_ntfs_write_check)(const void *);
int bfpilot_ntfs_image_mkdir(struct bfpilot_ntfs_image *image, uint64_t parent,
                            const char *name, size_t length, uint64_t ntfs_timestamp,
                            bfpilot_ntfs_write_check check, const void *context,
                            char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1]);
/* Data for a new file: fill returns bytes copied, 0 at a premature end, -1
 * when cancelled or another negative value on failure. */
struct bfpilot_ntfs_file_source {
    uint64_t total;
    bfntfs_fill fill;
    void *context;
    int keep_existing; /* refuse with -EEXIST instead of replacing */
};
/* Write the file under staged, then publish it as name in one transaction,
 * replacing the entry victim when nonzero. A refusal leaves name unchanged. */
int bfpilot_ntfs_image_create_file(struct bfpilot_ntfs_image *image, uint64_t parent,
                                  const char *staged, size_t staged_length,
                                  const char *name, size_t length, uint64_t ntfs_timestamp,
                                  const struct bfpilot_ntfs_file_source *source, uint64_t victim,
                                  bfpilot_ntfs_write_check check, const void *context,
                                  uint64_t *created,
                                  char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1]);
int bfpilot_ntfs_image_remove(struct bfpilot_ntfs_image *image, uint64_t parent,
                             const char *name, size_t length, uint64_t id,
                             bfpilot_ntfs_write_check check, const void *context,
                             char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1]);
int bfpilot_ntfs_image_rename(struct bfpilot_ntfs_image *image, uint64_t old_parent, uint64_t id,
                             const char *old_name, size_t old_length, uint64_t new_parent,
                             const char *new_name, size_t new_length,
                             bfpilot_ntfs_write_check check, const void *context,
                             char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1]);
/* Name of the step the most recent write call reached, for diagnostics. */
const char *bfpilot_ntfs_image_mkdir_stage(void);
/* Owner and mode of the opened image descriptor. */
void bfpilot_ntfs_image_owner(const struct bfpilot_ntfs_image *image, long *uid, unsigned *mode);

/* Returns bytes read, zero at EOF, or a negative errno. A transfer call may
 * request up to BFNTFS_MAX_READ bytes. Discard results after any error. */
ssize_t bfpilot_ntfs_image_pread(struct bfpilot_ntfs_image *image, uint64_t id, uint64_t at,
                                void *data, size_t length);

#endif
