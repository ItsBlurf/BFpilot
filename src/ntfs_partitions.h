#ifndef BFPILOT_NTFS_PARTITIONS_H
#define BFPILOT_NTFS_PARTITIONS_H

#include "ntfs_slate.h"

struct bfpilot_ntfs_extent {
    uint64_t start;
    uint64_t length;
};

/* Partition 0 selects a bare volume. Other values are 1-based primary table
 * slots. The reader returns zero on a full read or a negative errno. */
int bfpilot_ntfs_partition(bfntfs_read_at read, void *context, uint64_t length,
                          unsigned sector, unsigned partition,
                          struct bfpilot_ntfs_extent *out);

#endif
