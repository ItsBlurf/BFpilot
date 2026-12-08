#ifndef BFPILOT_NTFS_MOUNT_H
#define BFPILOT_NTFS_MOUNT_H

#include "ntfs_image.h"

int bfpilot_ntfs_mount_status(void);
int bfpilot_ntfs_mount_root(char out[BFPILOT_NTFS_GENERATION_LENGTH + 1], struct bfntfs_entry *);
/* Return the volume root length for a canonical generation-qualified path.
 * With member required, the generation root itself is excluded. */
size_t bfpilot_ntfs_root_length(const char *path, int member);
int bfpilot_ntfs_resolve(const char *path, struct bfntfs_entry *);
int bfpilot_ntfs_stat_entry(uint64_t id, struct bfntfs_entry *);
int bfpilot_ntfs_list_entries(uint64_t id, bfntfs_visit, void *);
ssize_t bfpilot_ntfs_read_entry(uint64_t id, uint64_t offset, void *, size_t);

#endif
