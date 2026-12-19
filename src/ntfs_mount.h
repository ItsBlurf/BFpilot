#ifndef BFPILOT_NTFS_MOUNT_H
#define BFPILOT_NTFS_MOUNT_H

#include "ntfs_image.h"

int bfpilot_ntfs_mount_root(char out[BFPILOT_NTFS_GENERATION_LENGTH + 1], struct bfntfs_entry *);
/* Return the volume root length for a canonical generation-qualified path.
 * With member required, the generation root itself is excluded. */
size_t bfpilot_ntfs_root_length(const char *path, int member);
int bfpilot_ntfs_resolve(const char *path, struct bfntfs_entry *);
struct bfpilot_ntfs_lease;
/* Pin the current image generation against cooperating writers. */
int bfpilot_ntfs_lease_acquire(const char *path, struct bfpilot_ntfs_lease **);
void bfpilot_ntfs_lease_release(struct bfpilot_ntfs_lease *);
int bfpilot_ntfs_folder_creation_enabled(void);
int bfpilot_ntfs_enable_writes(const char *root);
int bfpilot_ntfs_drive_editing(void);
/* The configured volume: test environment first, then the saved selection.
 * Returns -ENODEV when none is configured. */
int bfpilot_ntfs_selected_volume(char path[1024], int *writable);
/* Validate and save a console file or disk as the NTFS volume, using the bare
 * volume or the first NTFS partition. A null path clears the selection.
 * Refused with -EBUSY while a package source holds the image. */
int bfpilot_ntfs_select_volume(const char *path, int writable, unsigned *partition);
/* Save one partition of a USB drive as the volume, read-only. */
int bfpilot_ntfs_select_drive(const char *path, unsigned partition, char *opened_id);
int bfpilot_ntfs_selected_root(const char *path);
/* Active volume first, followed by previously opened read-only drives.
 * The visitor is called with the mount lock held and must not re-enter. */
typedef int (*bfpilot_ntfs_root_visit)(void *, const char *, const char *, unsigned, const struct bfntfs_entry *);
int bfpilot_ntfs_visit_roots(bfpilot_ntfs_root_visit visit, void *context);
uint64_t bfpilot_ntfs_device_hint(void);
/* Looks at each connected USB drive once and reports its NTFS partitions.
 * Returns the number of drives that could not be read, or -errno. */
struct bfpilot_ntfs_drive {
    char path[32];
    char generation[BFPILOT_NTFS_GENERATION_LENGTH+1];
    unsigned partition;
    uint64_t bytes;
};
int bfpilot_ntfs_find_drives(int (*found)(const struct bfpilot_ntfs_drive *, void *), void *context);
/* Diagnostic facts recorded for every folder creation attempt. */
struct bfpilot_ntfs_mkdir_detail {
    const char *stage;
    long euid, image_uid, registry_uid;
    unsigned image_mode, registry_mode;
    int registry_errno;
};
int bfpilot_ntfs_mkdir(const char *path, char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1],
                       struct bfpilot_ntfs_mkdir_detail *detail);
/* Write a file from source, replacing an existing file of that name.
 * Stage names the step reached, for diagnostics. */
int bfpilot_ntfs_upload(const char *path, const struct bfpilot_ntfs_file_source *source,
                        char next_generation[BFPILOT_NTFS_GENERATION_LENGTH + 1], const char **stage);
/* Remove a file or folder. Without recursive a folder must be empty. */
int bfpilot_ntfs_remove(const char *path, int recursive,
                        char next_generation[BFPILOT_NTFS_GENERATION_LENGTH + 1], const char **stage);
/* Rename or move within the same image generation; the target must not exist. */
int bfpilot_ntfs_rename(const char *path, const char *target,
                        char next_generation[BFPILOT_NTFS_GENERATION_LENGTH + 1], const char **stage);
/* Scan once per generation. The path must identify the volume root. */
int bfpilot_ntfs_mount_space(const char *path, struct bfntfs_info *);
/* IDs are valid only under the generation from which they were resolved. */
int bfpilot_ntfs_stat_entry(const char *path, uint64_t id, struct bfntfs_entry *);
int bfpilot_ntfs_list_entries(const char *path, uint64_t id, bfntfs_visit, void *);
ssize_t bfpilot_ntfs_read_entry(const char *path, uint64_t id, uint64_t offset, void *, size_t);

#endif
