#ifndef BFPILOT_NTFS_H
#define BFPILOT_NTFS_H

#include <stddef.h>
#include <stdint.h>

#define BFNTFS_ROOT UINT64_C(0)
#define BFNTFS_WORKSPACE_BYTES (512u * 1024u)
#define BFNTFS_WRITE_WORKSPACE_BYTES (2u * 1024u * 1024u)
#define BFNTFS_MAX_READ (2u * 1024u * 1024u)
/* Largest single data write the writer accepts. */
#define BFNTFS_MAX_WRITE (1u * 1024u * 1024u)

enum bfntfs_status {
    BFNTFS_OK = 0,
    BFNTFS_ARGUMENT,
    BFNTFS_IO,
    BFNTFS_INVALID_IMAGE,
    BFNTFS_UNSUPPORTED,
    BFNTFS_NO_ENTRY,
    BFNTFS_STALE,
    BFNTFS_NOT_DIRECTORY,
    BFNTFS_IS_DIRECTORY,
    BFNTFS_CANCELLED,
    BFNTFS_EXISTS,
    BFNTFS_NO_SPACE,
    BFNTFS_ACCESS_DENIED,
};

enum bfntfs_kind { BFNTFS_FILE = 1, BFNTFS_DIRECTORY, BFNTFS_REPARSE };

typedef int (*bfntfs_read_at)(void *, uint64_t, void *, size_t);

/* The reader fills the supplied destination completely or returns nonzero.
 * Offsets are relative to the volume, which may begin within a disk image.
 * Its identity must stay fixed across calls using the returned entry IDs.
 * The C caller owns all buffers. Scratch must be distinct from other inputs
 * and outputs. Do not reuse it from the entry callback or another thread. */
struct bfntfs_source {
    void *context;
    bfntfs_read_at read;
    uint64_t length;
};

typedef int (*bfntfs_write_at)(void *, uint64_t, const void *, size_t);
typedef int (*bfntfs_flush)(void *);

/* The exclusive owner must keep the volume identity stable through the call.
 * Callbacks perform complete writes and durable flushes or return nonzero.
 * Writable admission reads the journal before the first write. */
struct bfntfs_write_source {
    struct bfntfs_source source;
    bfntfs_write_at write;
    bfntfs_flush flush;
};

int bfntfs_check_write(const struct bfntfs_source *, void *, size_t, uint32_t *stage);
int bfntfs_mkdir(const struct bfntfs_write_source *, void *, size_t, uint64_t parent,
                 const char *, size_t, uint64_t ntfs_timestamp);

/* Fill up to the requested bytes into the buffer. Return the count, 0 at a
 * premature end, -1 when cancelled, or another negative value on failure. */
typedef ptrdiff_t (*bfntfs_fill)(void *, void *, size_t);
/* Write total bytes from fill under the staged name, then rename it to name
 * in one transaction, replacing victim (an existing entry ID) when nonzero.
 * Any refusal removes the staged file and leaves name untouched. */
int bfntfs_create_file(const struct bfntfs_write_source *, void *scratch, size_t scratch_size,
                       void *data, size_t data_size, uint64_t parent,
                       const char *staged, size_t staged_length, const char *name, size_t length,
                       uint64_t ntfs_timestamp, uint64_t total, bfntfs_fill fill, void *context,
                       uint64_t victim, uint64_t *created);
/* Remove one file or empty directory name identified by its entry ID. */
int bfntfs_remove(const struct bfntfs_write_source *, void *, size_t, uint64_t parent,
                  const char *, size_t, uint64_t id);
/* Rename or move one entry; the destination name must not exist. */
int bfntfs_rename(const struct bfntfs_write_source *, void *, size_t, uint64_t old_parent, uint64_t id,
                  const char *old_name, size_t old_length, uint64_t new_parent,
                  const char *new_name, size_t new_length);

struct bfntfs_info {
    uint64_t serial;
    uint64_t volume_bytes;
    uint64_t free_bytes; /* Valid only when requested with scan_free != 0. */
    uint32_t sector_bytes;
    uint32_t cluster_bytes;
    uint32_t record_bytes;
    uint16_t flags;
    uint8_t major;
    uint8_t minor;
    uint32_t dirty; /* Raw NTFS dirty bit. Other flags can also block writes. */
};

struct bfntfs_entry {
    uint64_t id;
    uint64_t size;
    int64_t modified; /* Whole Unix seconds. */
    uint32_t attributes;
    uint32_t kind;
};

/* Names are UTF-8 and length-delimited. The callback should copy anything it
 * retains. Nonzero stops enumeration with BFNTFS_CANCELLED. Dispose of
 * accumulated results on error. NTFS metadata and DOS-only aliases are
 * omitted. Enumeration metadata comes from the directory index. Stat and
 * read recheck the sequence-numbered identity against the live file record. */
typedef int (*bfntfs_visit)(void *, const char *, size_t,
                            const struct bfntfs_entry *);

int bfntfs_volume(const struct bfntfs_source *, void *, size_t, int scan_free,
                  struct bfntfs_info *);
int bfntfs_list(const struct bfntfs_source *, void *, size_t, uint64_t parent,
                bfntfs_visit, void *);
/* Exact name comparison. Use the matching UTF-8 spelling returned by list. */
int bfntfs_lookup(const struct bfntfs_source *, void *, size_t, uint64_t parent,
                  const char *, size_t, struct bfntfs_entry *);
int bfntfs_stat(const struct bfntfs_source *, void *, size_t, uint64_t id,
                struct bfntfs_entry *);
/* Reads at EOF succeed with zero bytes. Reparse points cannot be followed. */
int bfntfs_pread(const struct bfntfs_source *, void *, size_t, uint64_t id,
                 uint64_t offset, void *, size_t, size_t *read_bytes);

#endif
