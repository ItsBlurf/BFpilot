#include "ntfs_image.h"
#include "fs_at.h"
#include "ntfs_partitions.h"
#include "../third_party/unrar-ps5/lzma2601/C/Sha256.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#ifdef __linux__
#include <linux/fs.h>
#else
#include <sys/disk.h>
#endif
#include <sys/stat.h>
#include <time.h>

#ifdef BFPILOT_NTFS_TEST_HOOKS
/* Host tests: report whole-second timestamps and refuse explicit times, as
 * a console filesystem may, so same-second writes keep the old identity. */
int bfpilot_ntfs_identity_test_hold;
static int coarse_stat(int rc, struct stat *st) {
    if (!rc && bfpilot_ntfs_identity_test_hold) {
        st->st_mtim.tv_nsec = 0;
        st->st_ctim.tv_nsec = 0;
    }
    return rc;
}
#define fstat(fd, st) coarse_stat(fstat(fd, st), st)
#define lstat(path, st) coarse_stat(lstat(path, st), st)
#endif
#include <unistd.h>

_Static_assert(sizeof(off_t) >= sizeof(int64_t), "NTFS images require 64-bit offsets");

/* A raw drive answers whole sectors only and has no cache of its own. */
#define DRIVE_LINE (64u * 1024u)
#define DRIVE_LINES 8u
#define DRIVE_READ_MAX (1024u * 1024u)
struct drive_cache {
    unsigned sector;
    uint64_t revision; /* nonzero only for the live, explicitly enabled writer */
    uint64_t line[DRIVE_LINES], used[DRIVE_LINES], clock;
    unsigned char data[DRIVE_LINES][DRIVE_LINE];
};

struct bfpilot_ntfs_image {
    char *path;
    void *scratch;
    struct stat identity;
    struct bfpilot_ntfs_extent extent;
    struct bfntfs_source source;
    int fd;
    int io_error;
    uint64_t size;
    struct drive_cache *drive; /* raw device only */
    uint64_t serial;
    bool busy;
    bool read_locked;
    bool wrote;
};

static bool is_drive(const struct stat *st) {
    return S_ISCHR(st->st_mode) || S_ISBLK(st->st_mode);
}

static bool same_file(const struct stat *before, const struct stat *after) {
    /* The system removes the name of an unplugged drive. */
    if (is_drive(before))
        return (before->st_mode & S_IFMT) == (after->st_mode & S_IFMT) &&
               before->st_dev == after->st_dev && before->st_ino == after->st_ino &&
               before->st_rdev == after->st_rdev;
    return S_ISREG(after->st_mode) && after->st_nlink &&
           before->st_dev == after->st_dev && before->st_ino == after->st_ino &&
           before->st_size == after->st_size;
}

static bool same_image(const struct stat *before, const struct stat *after) {
    if (!same_file(before, after))
        return false;
    /* Times of a drive's name say nothing about its contents. */
    if (is_drive(before))
        return true;
    return before->st_ctim.tv_sec == after->st_ctim.tv_sec &&
           before->st_ctim.tv_nsec == after->st_ctim.tv_nsec &&
           before->st_mtim.tv_sec == after->st_mtim.tv_sec &&
           before->st_mtim.tv_nsec == after->st_mtim.tv_nsec;
}

static void close_descriptor(struct bfpilot_ntfs_image *image) {
    if (image->fd >= 0) {
        close(image->fd);
        image->fd = -1;
    }
    image->read_locked = false;
}

int bfpilot_ntfs_image_check(struct bfpilot_ntfs_image *image) {
    if (!image || image->fd < 0)
        return -ESTALE;
    struct stat descriptor, named;
    if (fstat(image->fd, &descriptor) || lstat(image->path, &named) ||
        !same_image(&image->identity, &descriptor) || !same_image(&image->identity, &named)) {
        close_descriptor(image);
        return -ESTALE;
    }
    return 0;
}

int bfpilot_ntfs_image_read_lease(struct bfpilot_ntfs_image *image, int *lease) {
    if (!lease)
        return -EINVAL;
    *lease = -1;
    int rc = bfpilot_ntfs_image_check(image);
    if (rc || image->drive)
        return rc;
    int fd = open(image->path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    int locked = flock(fd, LOCK_SH | LOCK_NB);
    if (locked && errno != ENOTSUP && errno != EOPNOTSUPP) {
        rc = errno == EWOULDBLOCK ? -EBUSY : -errno;
    } else {
        struct stat descriptor;
        if (fstat(fd, &descriptor))
            rc = -errno;
        else if (!same_image(&image->identity, &descriptor))
            rc = -ESTALE;
        else
            rc = bfpilot_ntfs_image_check(image);
    }
    if (rc || locked)
        close(fd);
    else
        *lease = fd;
    return rc;
}

/* Reads whole sectors from the drive. */
static int drive_fetch(struct bfpilot_ntfs_image *image, uint64_t at, unsigned char *out, size_t length) {
    while (length) {
        size_t part = length < DRIVE_READ_MAX ? length : DRIVE_READ_MAX;
        ssize_t got = pread(image->fd, out, part, (off_t)at);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0 || got % 512)
            return image->io_error = got < 0 ? -errno : -EIO;
        at += (uint64_t)got;
        out += got;
        length -= (size_t)got;
    }
    return 0;
}

static int drive_read(struct bfpilot_ntfs_image *image, uint64_t at, unsigned char *out, size_t length) {
    struct drive_cache *cache = image->drive;
    while (length) {
        uint64_t line = at / DRIVE_LINE;
        size_t skip = (size_t)(at % DRIVE_LINE);
        if (!skip && length >= DRIVE_LINE) {
            size_t whole = length / DRIVE_LINE * DRIVE_LINE;
            int rc = drive_fetch(image, at, out, whole);
            if (rc)
                return rc;
            at += whole;
            out += whole;
            length -= whole;
            continue;
        }
        unsigned slot = 0;
        for (unsigned i = 0; i < DRIVE_LINES; i++) {
            if (cache->used[i] && cache->line[i] == line) {
                slot = i;
                break;
            }
            if (cache->used[i] < cache->used[slot])
                slot = i;
        }
        if (!cache->used[slot] || cache->line[slot] != line) {
            uint64_t start = line * DRIVE_LINE, left = image->size - start;
            cache->used[slot] = 0;
            int rc = drive_fetch(image, start, cache->data[slot], left < DRIVE_LINE ? (size_t)left : DRIVE_LINE);
            if (rc)
                return rc;
            cache->line[slot] = line;
        }
        cache->used[slot] = ++cache->clock;
        size_t part = DRIVE_LINE - skip < length ? DRIVE_LINE - skip : length;
        memcpy(out, cache->data[slot] + skip, part);
        at += part;
        out += part;
        length -= part;
    }
    return 0;
}

static int image_read(void *context, uint64_t at, void *out, size_t length) {
    struct bfpilot_ntfs_image *image = context;
    if (at > image->size || length > image->size - at)
        return -EINVAL;
    if (image->io_error) return image->io_error;
    if (image->drive)
        return drive_read(image, at, out, length);
    size_t used = 0;
    while (used < length) {
        ssize_t got = pread(image->fd, (char *)out + used, length - used, (off_t)(at + used));
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0) {
            image->io_error = got < 0 ? -errno : -EIO;
            return image->io_error;
        }
        used += (size_t)got;
    }
    return 0;
}

static int volume_read(void *context, uint64_t at, void *out, size_t length) {
    struct bfpilot_ntfs_image *image = context;
    if (at > image->extent.length || length > image->extent.length - at)
        return -EINVAL;
    return image_read(image, image->extent.start + at, out, length);
}

static int slate_status(int status) {
    switch (status) {
    case BFNTFS_OK: return 0;
    case BFNTFS_ARGUMENT: return -EINVAL;
    case BFNTFS_IO: return -EIO;
    case BFNTFS_INVALID_IMAGE: return -EBADMSG;
    case BFNTFS_UNSUPPORTED: return -ENOTSUP;
    case BFNTFS_NO_ENTRY: return -ENOENT;
    case BFNTFS_STALE: return -ESTALE;
    case BFNTFS_NOT_DIRECTORY: return -ENOTDIR;
    case BFNTFS_IS_DIRECTORY: return -EISDIR;
    case BFNTFS_CANCELLED: return -ECANCELED;
    case BFNTFS_EXISTS: return -EEXIST;
    case BFNTFS_NO_SPACE: return -ENOSPC;
    case BFNTFS_ACCESS_DENIED: return -EACCES;
    default: return -EIO;
    }
}

static int begin(struct bfpilot_ntfs_image *image) {
    if (!image)
        return -EINVAL;
    if (image->busy)
        return -EBUSY;
    int rc = bfpilot_ntfs_image_check(image);
    if (rc)
        return rc;
    /* Nothing here writes to a drive, so there is nobody to lock out. */
    if (image->drive) {
        image->busy = true;
        image->io_error = 0;
        return 0;
    }
    if (!flock(image->fd, LOCK_SH | LOCK_NB)) {
        image->read_locked = true;
        rc = bfpilot_ntfs_image_check(image);
        if (rc)
            return rc;
    } else if (errno != ENOTSUP && errno != EOPNOTSUPP) {
        return errno == EWOULDBLOCK ? -EBUSY : -errno;
    }
    image->busy = true;
    image->io_error = 0;
    return 0;
}

static int finish(struct bfpilot_ntfs_image *image, int status) {
    image->busy = false;
    int rc = bfpilot_ntfs_image_check(image);
    if (image->read_locked) {
        image->read_locked = false;
        if (!rc && flock(image->fd, LOCK_UN)) {
            rc = -errno;
            close_descriptor(image);
        }
    }
    if (rc)
        return rc;
    if (image->io_error) {
        close_descriptor(image);
        return image->io_error;
    }
    /* The disk itself read fine, so the volume points outside itself. */
    if (status == BFNTFS_IO)
        return -EBADMSG;
    return slate_status(status);
}

/* The writer may change part of a sector. Keep both ends inside the
 * validated extent and preserve every byte outside the requested range. */
static int drive_store(struct bfpilot_ntfs_image *w, uint64_t at, const unsigned char *data, size_t left) {
    const size_t sector = w->drive->sector;
    if (!w->drive->revision || !sector) return -EROFS;
    unsigned char block[4096];
    while (left) {
        size_t skip = at % sector;
        uint64_t base = at - skip;
        size_t n = left < DRIVE_READ_MAX ? left : DRIVE_READ_MAX;
        const unsigned char *src = data;
        size_t bytes = n - n % sector;
        if (skip || !bytes) {
            if (skip && n > sector - skip) n = sector - skip;
            bytes = sector;
            int rc = drive_fetch(w, base, block, sector);
            if (rc) return rc;
            memcpy(block + skip, data, n);
            src = block;
        } else n = bytes;
        if (base < w->extent.start || bytes > w->extent.length ||
            base - w->extent.start > w->extent.length - bytes) return -EINVAL;
        ssize_t result;
        do result = pwrite(w->fd, src, bytes, (off_t)base); while (result < 0 && errno == EINTR);
        if (result != (ssize_t)bytes) return result < 0 ? -errno : -EIO;
        w->wrote = true;
        memset(w->drive->used, 0, sizeof(w->drive->used));
        at += n;
        data += n;
        left -= n;
    }
    return 0;
}

static int volume_write(void *context, uint64_t at, const void *data, size_t length) {
    struct bfpilot_ntfs_image *writer = context;
    if (writer->io_error)
        return writer->io_error;
    int rc = bfpilot_ntfs_image_check(writer);
    if (rc)
        return writer->io_error = rc;
    if (at > writer->extent.length || length > writer->extent.length - at)
        return writer->io_error = -EINVAL;
    uint64_t offset = writer->extent.start + at;
    if (writer->drive) {
        if ((rc = drive_store(writer, offset, data, length))) writer->io_error = rc;
        return rc;
    }
    size_t used = 0;
    while (used < length) {
        ssize_t n = pwrite(writer->fd, (const char *)data + used, length - used,
                           (off_t)(offset + used));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return writer->io_error = n < 0 ? -errno : -EIO;
        used += (size_t)n;
    }
    struct stat descriptor, named;
    if (fstat(writer->fd, &descriptor) || lstat(writer->path, &named) ||
        !same_file(&writer->identity, &descriptor) || !same_image(&descriptor, &named))
        return writer->io_error = -ESTALE;
    writer->identity = descriptor;
    writer->wrote = true;
    return 0;
}

static bool time_after(const struct timespec *a, const struct timespec *b) {
    return a->tv_sec > b->tv_sec || (a->tv_sec == b->tv_sec && a->tv_nsec > b->tv_nsec);
}

/* Rewrite one byte of the volume with its own value once the wall clock is
 * past the previous identity's second, so an ordinary write moves the
 * modification time forward without changing any data. */
static int rewrite_after(struct bfpilot_ntfs_image *writer, const struct stat *before) {
    for (int waited = 0;; waited += 50) {
        struct timespec now;
        if (clock_gettime(CLOCK_REALTIME, &now))
            return -errno;
        if (now.tv_sec > before->st_mtim.tv_sec)
            break;
        if (waited >= 3000)
            return -ESTALE;
        struct timespec pause = {0, 50 * 1000 * 1000};
        nanosleep(&pause, NULL);
    }
    /* Filesystem timestamps can lag the wall clock by a tick at rollover.
       Revalidate the handle after the wait, before touching any data. */
    struct timespec settle = {0, 50 * 1000 * 1000};
    nanosleep(&settle, NULL);
    int rc = bfpilot_ntfs_image_check(writer);
    if (rc)
        return rc;
    unsigned char byte;
    off_t at = (off_t)writer->extent.start;
    ssize_t n;
    do n = pread(writer->fd, &byte, 1, at); while (n < 0 && errno == EINTR);
    if (n != 1)
        return n < 0 ? -errno : -EIO;
    do n = pwrite(writer->fd, &byte, 1, at); while (n < 0 && errno == EINTR);
    if (n != 1)
        return n < 0 ? -errno : -EIO;
    return 0;
}

/* The generation derives from file identity. Filesystems with coarse
 * timestamps can leave the modification time unchanged by a write in the
 * same second, which would republish the previous generation. Move it
 * strictly past the pre-write value so every write yields a new, never
 * repeated identity: by setting the time, or, where that is refused, by an
 * ordinary same-value write after the clock passes the old second. If the
 * identity still does not move, report ESTALE rather than republish. */
static int advance_identity(struct bfpilot_ntfs_image *writer, const struct stat *before) {
    int refuse_times = 0;
#ifdef BFPILOT_NTFS_TEST_HOOKS
    refuse_times = bfpilot_ntfs_identity_test_hold;
#endif
    if (time_after(&writer->identity.st_mtim, &before->st_mtim))
        return 0;
    struct timespec times[2] = {{0, UTIME_OMIT}, before->st_mtim};
    times[1].tv_sec += 1;
    times[1].tv_nsec = 0;
    if (refuse_times || bfpilot_fs_futimens(writer->fd, times)) {
        if (!refuse_times && (errno == EIO || errno == ESTALE || errno == EBADF || errno == EFAULT))
            return -errno;
        int rc = rewrite_after(writer, before);
        if (rc)
            return rc;
    }
    struct stat descriptor, named;
    if (fstat(writer->fd, &descriptor) || lstat(writer->path, &named) ||
        !same_file(&writer->identity, &descriptor) || !same_image(&descriptor, &named) ||
        !time_after(&descriptor.st_mtim, &before->st_mtim))
        return -ESTALE;
    writer->identity = descriptor;
    return 0;
}

static int volume_flush(void *context) {
    struct bfpilot_ntfs_image *writer = context;
    if (writer->io_error)
        return writer->io_error;
    int rc = bfpilot_ntfs_image_check(writer);
    if (rc)
        return writer->io_error = rc;
    do {
#ifndef __linux__
        if (writer->drive) rc = ioctl(writer->fd, DIOCGFLUSH);
        else
#endif
        rc = fsync(writer->fd);
    } while (rc && errno == EINTR);
    return rc ? (writer->io_error = -errno) : 0;
}

static void format_generation(const struct bfpilot_ntfs_image *, char *);

/* Callers serialize writers on one image, so a plain static is sufficient. */
static const char *mkdir_stage = "";

const char *bfpilot_ntfs_image_mkdir_stage(void) {
    return mkdir_stage;
}

void bfpilot_ntfs_image_owner(const struct bfpilot_ntfs_image *image, long *uid, unsigned *mode) {
    *uid = (long)image->identity.st_uid;
    *mode = (unsigned)image->identity.st_mode;
}

/* One guarded write: exclusive lock, identity recheck, caller check, then
 * the Slate operation. Callers serialize writers on one image. */
typedef int (*write_operation)(const struct bfntfs_write_source *, void *scratch, void *context);

static int guarded_write(struct bfpilot_ntfs_image *image, bfpilot_ntfs_write_check check,
                         const void *check_context, write_operation operation, void *context,
                         char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1]) {
    if (generation)
        generation[0] = 0;
    mkdir_stage = "reader-busy";
    if (!image || image->busy)
        return -EBUSY;
    mkdir_stage = "reader-identity";
    int rc = bfpilot_ntfs_image_check(image);
    if (rc)
        return rc;
    mkdir_stage = "drive-read-only";
    if (image->drive) {
        if (!image->drive->revision) return -EROFS;
        if (check && (rc = check(check_context))) return rc;
        void *scratch = malloc(BFNTFS_WRITE_WORKSPACE_BYTES);
        if (!scratch) return -ENOMEM;
        struct bfntfs_write_source backing = {
            {image, volume_read, image->extent.length}, volume_write, volume_flush
        };
        mkdir_stage = "drive-write";
        image->wrote = false;
        rc = operation(&backing, scratch, context);
        free(scratch);
        if (!image->io_error && image->wrote) volume_flush(image);
        if (image->io_error || rc == -EIO || rc == -EFAULT || rc == -EBADF || rc == -ESTALE) {
            mkdir_stage = "drive-io";
            image->drive->revision = 0;
            close_descriptor(image);
            return image->io_error ? image->io_error : rc;
        }
        if (image->wrote) {
            ++image->drive->revision;
            if (generation) format_generation(image, generation);
        }
        return rc;
    }
    mkdir_stage = "image-open";
    int fd = open(image->path, O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    struct bfpilot_ntfs_image writer = {
        .path = image->path, .identity = image->identity, .extent = image->extent,
        .serial = image->serial, .fd = fd, .size = image->size,
    };
    struct stat before = image->identity;
    mkdir_stage = "image-lock";
    if (flock(fd, LOCK_EX | LOCK_NB)) {
        rc = errno == EWOULDBLOCK ? -EBUSY : -errno;
    } else {
        mkdir_stage = "writer-identity";
        rc = bfpilot_ntfs_image_check(&writer);
        before = writer.identity;
        if (!rc && check) {
            mkdir_stage = "write-check";
            rc = check(check_context);
        }
        if (!rc) {
            mkdir_stage = "workspace";
            writer.scratch = malloc(BFNTFS_WRITE_WORKSPACE_BYTES);
            if (!writer.scratch)
                rc = -ENOMEM;
        }
    }
    if (!rc) {
        struct bfntfs_write_source backing = {
            {&writer, volume_read, writer.extent.length}, volume_write, volume_flush,
        };
        mkdir_stage = "ntfs-write";
        rc = operation(&backing, writer.scratch, context);
        if (!writer.io_error && writer.wrote) {
            int advanced = advance_identity(&writer, &before);
            if (advanced)
                writer.io_error = advanced;
        }
        if (writer.io_error) {
            mkdir_stage = "image-io";
            rc = writer.io_error;
        }
        /* A refused operation may still have rewritten journal metadata, so
         * report the resulting generation whenever the image is intact. */
        if (!writer.io_error) {
            const char *failed_stage = mkdir_stage;
            mkdir_stage = rc ? "refused-identity" : "published-identity";
            int identity = bfpilot_ntfs_image_check(&writer);
            if (identity && !rc)
                rc = identity;
            else if (!identity && generation)
                format_generation(&writer, generation);
            if (rc && rc != -EEXIST)
                mkdir_stage = failed_stage;
        }
    }
    free(writer.scratch);
    close_descriptor(&writer);
    return rc;
}

struct mkdir_args {
    uint64_t parent, timestamp;
    const char *name;
    size_t length;
};

static int mkdir_operation(const struct bfntfs_write_source *backing, void *scratch, void *context) {
    const struct mkdir_args *a = context;
    return slate_status(bfntfs_mkdir(backing, scratch, BFNTFS_WRITE_WORKSPACE_BYTES,
                                     a->parent, a->name, a->length, a->timestamp));
}

int bfpilot_ntfs_image_mkdir(struct bfpilot_ntfs_image *image, uint64_t parent,
                            const char *name, size_t length, uint64_t timestamp,
                            bfpilot_ntfs_write_check check, const void *context,
                            char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1]) {
    struct mkdir_args args = {parent, timestamp, name, length};
    return guarded_write(image, check, context, mkdir_operation, &args, generation);
}

struct create_args {
    const struct bfpilot_ntfs_file_source *source;
    uint64_t parent, timestamp, victim, *created;
    const char *staged, *name;
    size_t staged_length, length;
};

static int create_operation(const struct bfntfs_write_source *backing, void *scratch, void *context) {
    const struct create_args *a = context;
    void *data = malloc(BFNTFS_MAX_WRITE);
    if (!data)
        return -ENOMEM;
    int rc = slate_status(bfntfs_create_file(backing, scratch, BFNTFS_WRITE_WORKSPACE_BYTES,
                                             data, BFNTFS_MAX_WRITE, a->parent,
                                             a->staged, a->staged_length, a->name, a->length,
                                             a->timestamp, a->source->total, a->source->fill,
                                             a->source->context, a->victim, a->created));
    free(data);
    return rc;
}

int bfpilot_ntfs_image_create_file(struct bfpilot_ntfs_image *image, uint64_t parent,
                                  const char *staged, size_t staged_length,
                                  const char *name, size_t length, uint64_t timestamp,
                                  const struct bfpilot_ntfs_file_source *source, uint64_t victim,
                                  bfpilot_ntfs_write_check check, const void *context,
                                  uint64_t *created,
                                  char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1]) {
    if (!source || !source->fill || !created)
        return -EINVAL;
    struct create_args args = {source, parent, timestamp, victim, created,
                               staged, name, staged_length, length};
    return guarded_write(image, check, context, create_operation, &args, generation);
}

struct remove_args {
    uint64_t parent, id;
    const char *name;
    size_t length;
};

static int remove_operation(const struct bfntfs_write_source *backing, void *scratch, void *context) {
    const struct remove_args *a = context;
    return slate_status(bfntfs_remove(backing, scratch, BFNTFS_WRITE_WORKSPACE_BYTES,
                                      a->parent, a->name, a->length, a->id));
}

int bfpilot_ntfs_image_remove(struct bfpilot_ntfs_image *image, uint64_t parent,
                             const char *name, size_t length, uint64_t id,
                             bfpilot_ntfs_write_check check, const void *context,
                             char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1]) {
    struct remove_args args = {parent, id, name, length};
    return guarded_write(image, check, context, remove_operation, &args, generation);
}

struct rename_args {
    uint64_t old_parent, id, new_parent;
    const char *old_name, *new_name;
    size_t old_length, new_length;
};

static int rename_operation(const struct bfntfs_write_source *backing, void *scratch, void *context) {
    const struct rename_args *a = context;
    return slate_status(bfntfs_rename(backing, scratch, BFNTFS_WRITE_WORKSPACE_BYTES,
                                      a->old_parent, a->id, a->old_name, a->old_length,
                                      a->new_parent, a->new_name, a->new_length));
}

int bfpilot_ntfs_image_rename(struct bfpilot_ntfs_image *image, uint64_t old_parent, uint64_t id,
                             const char *old_name, size_t old_length, uint64_t new_parent,
                             const char *new_name, size_t new_length,
                             bfpilot_ntfs_write_check check, const void *context,
                             char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1]) {
    struct rename_args args = {old_parent, id, new_parent, old_name, new_name, old_length, new_length};
    return guarded_write(image, check, context, rename_operation, &args, generation);
}

int bfpilot_ntfs_drive_path(const char *path) {
#ifdef __linux__
    static const char prefix[] = "/dev/loop"; /* host tests */
#else
    static const char prefix[] = "/dev/da"; /* USB storage */
#endif
    if (strncmp(path, prefix, sizeof(prefix) - 1))
        return 0;
    const char *number = path + sizeof(prefix) - 1;
    size_t digits = strspn(number, "0123456789");
    if (!digits || digits > 2) return 0;
    if (!number[digits]) return 1;
    /* A kernel partition node already starts at the partition boundary. */
    const char *part = number + digits;
    if (*part != 'p' || part[1] < '1' || part[1] > '9') return 0;
    size_t n = strspn(part + 1, "0123456789");
    return n <= 2 && !part[n+1];
}

static int drive_size(int fd, uint64_t *size, unsigned *sector) {
#ifdef __linux__
    int bytes = 0;
    if (ioctl(fd, BLKGETSIZE64, size) || ioctl(fd, BLKSSZGET, &bytes))
        return -errno;
    *sector = (unsigned)bytes;
#else
    off_t media = 0;
    u_int bytes = 0;
    if (ioctl(fd, DIOCGMEDIASIZE, &media) || ioctl(fd, DIOCGSECTORSIZE, &bytes))
        return -errno;
    *size = media > 0 ? (uint64_t)media : 0;
    *sector = bytes;
#endif
    if (!*size) return -ENXIO;
    if ((*sector != 512 && *sector != 4096) || *size % *sector)
        return -ENOTSUP;
    return 0;
}

static int open_source(const char *path, unsigned *logical_sector,
                           struct bfpilot_ntfs_image **out) {
    if (!out)
        return -EINVAL;
    *out = NULL;
    if (!path || path[0] != '/')
        return -EINVAL;
    struct stat before, descriptor;
    if (lstat(path, &before))
        return -errno;
    bool drive = is_drive(&before) && bfpilot_ntfs_drive_path(path);
    if (!S_ISREG(before.st_mode) && !drive)
        return -ENOTSUP;
    if (!drive && before.st_size <= 0)
        return -EINVAL;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    int rc = 0;
    if (fstat(fd, &descriptor))
        rc = -errno;
    else if (!same_image(&before, &descriptor))
        rc = -ESTALE;
    struct bfpilot_ntfs_image *image = rc ? NULL : calloc(1, sizeof(*image));
    if (!image) {
        close(fd);
        return rc ? rc : -ENOMEM;
    }
    image->fd = fd;
    image->identity = descriptor;
    image->path = strdup(path);
    image->scratch = malloc(BFNTFS_WORKSPACE_BYTES);
    image->size = (uint64_t)descriptor.st_size;
    if (drive)
        image->drive = calloc(1, sizeof(*image->drive));
    if (!image->path || !image->scratch || (drive && !image->drive))
        rc = -ENOMEM;
    if (!rc && drive)
        rc = drive_size(fd, &image->size, logical_sector);
    if (!rc && drive) image->drive->sector = *logical_sector;
    if (!rc)
        rc = bfpilot_ntfs_image_check(image);
    if (rc) {
        bfpilot_ntfs_image_close(image);
        return rc;
    }
    *out = image;
    return 0;
}

int bfpilot_ntfs_drive_open(const char *path, unsigned *sector, struct bfpilot_ntfs_image **out) {
    if (!path || !sector || !out || !bfpilot_ntfs_drive_path(path)) return -EINVAL;
    int rc = open_source(path, sector, out);
    if (!rc && !(*out)->drive) {
        bfpilot_ntfs_image_close(*out);
        *out = NULL;
        return -ENOTSUP;
    }
    return rc;
}

/* Reuse the same read-only descriptor and sector cache across candidate slots.
 * A failed device read is terminal even if it returned a format-like errno. */
int bfpilot_ntfs_probe_slot(struct bfpilot_ntfs_image *image, unsigned sector, unsigned partition,
                            struct bfntfs_info *info) {
    if (!image || !info || image->fd < 0 || image->io_error) return -EIO;
    int rc = bfpilot_ntfs_partition(image_read, image, image->size,
                                    sector, partition, &image->extent);
    if (image->io_error) return -EIO;
    if (rc) return rc;
    image->source = (struct bfntfs_source){image, volume_read, image->extent.length};
    rc = bfpilot_ntfs_image_info(image, 0, info);
    if (image->io_error) return -EIO;
    if (!rc) image->serial = info->serial;
    return rc;
}

int bfpilot_ntfs_image_open(const char *path, unsigned sector, unsigned partition,
                           struct bfpilot_ntfs_image **out) {
    int rc = open_source(path, &sector, out);
    if (rc) return rc;
    struct bfntfs_info info;
    rc = bfpilot_ntfs_probe_slot(*out, sector, partition, &info);
    if (rc) {
        bfpilot_ntfs_image_close(*out);
        *out = NULL;
    }
    return rc;
}

void bfpilot_ntfs_image_close(struct bfpilot_ntfs_image *image) {
    if (image && !image->busy) {
        close_descriptor(image);
        free(image->scratch);
        free(image->drive);
        free(image->path);
        free(image);
    }
}

static void format_generation(const struct bfpilot_ntfs_image *image, char *out) {
    const struct stat *st = &image->identity;
    struct timespec changed = st->st_mtim, status = st->st_ctim;
    if (image->drive)
        changed = status = (struct timespec){0};
    const uint64_t identity[] = {
        (uint64_t)st->st_dev, (uint64_t)st->st_ino, image->size,
        (uint64_t)changed.tv_sec, (uint64_t)changed.tv_nsec,
        (uint64_t)status.tv_sec, (uint64_t)status.tv_nsec,
        image->extent.start, image->extent.length, image->serial,
    };
    const char domain[] = "BFpilot NTFS image generation 1";
    uint8_t digest[32];
    CSha256 hash;
    Sha256_Init(&hash);
    Sha256_Update(&hash, (const uint8_t *)domain, sizeof(domain));
    Sha256_Update(&hash, (const uint8_t *)identity, sizeof(identity));
    Sha256_Update(&hash, (const uint8_t *)image->path, strlen(image->path));
    if (image->drive && image->drive->revision)
        Sha256_Update(&hash, (const unsigned char *)&image->drive->revision, sizeof(image->drive->revision));
    Sha256_Final(&hash, digest);
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < BFPILOT_NTFS_GENERATION_LENGTH / 2; i++) {
        out[2 * i] = hex[digest[i] >> 4];
        out[2 * i + 1] = hex[digest[i] & 15];
    }
    out[BFPILOT_NTFS_GENERATION_LENGTH] = 0;
}

int bfpilot_ntfs_drive_writable(const struct bfpilot_ntfs_image *image) {
    return image && image->fd >= 0 && image->drive && image->drive->revision;
}

/* No on-disk write permission. Revalidate the device, partition, volume
 * serial and flush support through the new handle before any modification. */
int bfpilot_ntfs_drive_enable(struct bfpilot_ntfs_image *image, unsigned partition, uint32_t *stage) {
    if (!image || !image->drive || image->drive->revision) return -EINVAL;
    int rc = bfpilot_ntfs_image_check(image);
    if (rc) return rc;
    int fd = open(image->path, O_RDWR | O_EXCL | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -errno;
    struct bfpilot_ntfs_image check = *image;
    check.fd = fd;
    check.drive = calloc(1, sizeof(*check.drive));
    if (!check.drive) { close(fd); return -ENOMEM; }
    rc = bfpilot_ntfs_image_check(&check);
    if (!rc) rc = drive_size(fd, &check.size, &check.drive->sector);
    if (!rc && (check.size != image->size || check.drive->sector != image->drive->sector))
        rc = -ESTALE;
    struct bfntfs_info info;
    if (!rc) rc = bfpilot_ntfs_probe_slot(&check, check.drive->sector, partition, &info);
    if (!rc && (check.extent.start != image->extent.start || check.extent.length != image->extent.length ||
                check.serial != image->serial)) rc = -ESTALE;
    if (!rc && (info.dirty || info.sector_bytes != check.drive->sector ||
                (info.record_bytes != 1024 && info.record_bytes != 4096))) rc = -EROFS;
    if (!rc) {
        void *scratch = malloc(BFNTFS_WRITE_WORKSPACE_BYTES);
        if (!scratch) rc = -ENOMEM;
        else {
            int status = bfntfs_check_write(&check.source, scratch, BFNTFS_WRITE_WORKSPACE_BYTES, stage);
            rc = check.io_error ? check.io_error : slate_status(status);
            free(scratch);
        }
    }
    if (!rc) rc = volume_flush(&check);
    struct timespec now;
    if (!rc && clock_gettime(CLOCK_MONOTONIC, &now)) rc = -errno;
    if (rc) {
        close_descriptor(&check);
        free(check.drive);
        return rc;
    }
    check.drive->revision = 1 + (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
    close_descriptor(image);
    free(image->drive);
    *image = check;
    image->source.context = image;
    return 0;
}

int bfpilot_ntfs_image_generation(struct bfpilot_ntfs_image *image,
                                 char out[BFPILOT_NTFS_GENERATION_LENGTH + 1]) {
    if (!out)
        return -EINVAL;
    out[0] = 0;
    int rc = begin(image);
    if (rc)
        return rc;
    format_generation(image, out);
    rc = finish(image, BFNTFS_OK);
    if (rc)
        out[0] = 0;
    return rc;
}

int bfpilot_ntfs_image_info(struct bfpilot_ntfs_image *image, int scan_free,
                           struct bfntfs_info *out) {
    if (!out)
        return -EINVAL;
    int rc = begin(image);
    if (rc)
        return rc;
    struct bfntfs_info info;
    int status = bfntfs_volume(&image->source, image->scratch, BFNTFS_WORKSPACE_BYTES,
                               scan_free, &info);
    rc = finish(image, status);
    if (!rc)
        *out = info;
    return rc;
}

int bfpilot_ntfs_image_list(struct bfpilot_ntfs_image *image, uint64_t parent,
                           bfntfs_visit visit, void *context) {
    if (!visit)
        return -EINVAL;
    int rc = begin(image);
    if (rc)
        return rc;
    int status = bfntfs_list(&image->source, image->scratch, BFNTFS_WORKSPACE_BYTES,
                             parent, visit, context);
    return finish(image, status);
}

int bfpilot_ntfs_image_lookup(struct bfpilot_ntfs_image *image, uint64_t parent,
                             const char *name, size_t length, struct bfntfs_entry *out) {
    if (!out)
        return -EINVAL;
    int rc = begin(image);
    if (rc)
        return rc;
    struct bfntfs_entry entry;
    int status = bfntfs_lookup(&image->source, image->scratch, BFNTFS_WORKSPACE_BYTES,
                               parent, name, length, &entry);
    rc = finish(image, status);
    if (!rc)
        *out = entry;
    return rc;
}

int bfpilot_ntfs_image_stat(struct bfpilot_ntfs_image *image, uint64_t id,
                           struct bfntfs_entry *out) {
    if (!out)
        return -EINVAL;
    int rc = begin(image);
    if (rc)
        return rc;
    struct bfntfs_entry entry;
    int status = bfntfs_stat(&image->source, image->scratch, BFNTFS_WORKSPACE_BYTES, id, &entry);
    rc = finish(image, status);
    if (!rc)
        *out = entry;
    return rc;
}

ssize_t bfpilot_ntfs_image_pread(struct bfpilot_ntfs_image *image, uint64_t id, uint64_t at,
                                void *data, size_t length) {
    if (!data || length > BFNTFS_MAX_READ)
        return -EINVAL;
    int rc = begin(image);
    if (rc)
        return rc;
    size_t got;
    int status = bfntfs_pread(&image->source, image->scratch, BFNTFS_WORKSPACE_BYTES,
                              id, at, data, length, &got);
    rc = finish(image, status);
    return rc ? rc : (ssize_t)got;
}
