#include "ntfs_image.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char small_name[] = "Résumé.txt";
static const char large_name[] = "Music-🎵.bin";

struct listing {
    struct bfpilot_ntfs_image *image;
    struct bfntfs_entry small;
    struct bfntfs_entry large;
    unsigned count;
    int cancel;
};

static int visit(void *context, const char *name, size_t length, const struct bfntfs_entry *entry) {
    struct listing *list = context;
    struct bfntfs_info info;
    assert(bfpilot_ntfs_image_info(list->image, 0, &info) == -EBUSY);
    assert(entry->kind == BFNTFS_FILE);
    if (length == sizeof(small_name) - 1 && !memcmp(name, small_name, length))
        list->small = *entry;
    else if (length == sizeof(large_name) - 1 && !memcmp(name, large_name, length))
        list->large = *entry;
    else
        assert(!"unexpected directory entry");
    ++list->count;
    return list->cancel;
}

static int owned_fd(const int *before, size_t count) {
    int found = -1;
    for (size_t fd = 0; fd < count; ++fd) {
        int flags = fcntl((int)fd, F_GETFD);
        if (flags == -1 || before[fd] != -1)
            continue;
        assert(found == -1 && (flags & FD_CLOEXEC));
        int status = fcntl((int)fd, F_GETFL);
        assert(status >= 0 && (status & O_ACCMODE) == O_RDONLY && (status & O_NONBLOCK));
        found = (int)fd;
    }
    return found;
}

static uint64_t regular_image(const char *path, unsigned sector, unsigned partition, int dirty) {
    int before[256];
    for (size_t fd = 0; fd < sizeof(before) / sizeof(*before); ++fd)
        before[fd] = fcntl((int)fd, F_GETFD);
    struct bfpilot_ntfs_image *image;
    assert(!bfpilot_ntfs_image_open(path, sector, partition, &image));
    int fd = owned_fd(before, sizeof(before) / sizeof(*before));
    assert(fd >= 0 && write(fd, "x", 1) == -1 && errno == EBADF);

    struct bfntfs_info info;
    assert(!bfpilot_ntfs_image_info(image, 0, &info));
    assert(info.serial && info.sector_bytes == sector && info.major == 3 && info.minor == 1);
    assert(info.volume_bytes > 0 && !info.free_bytes && info.dirty == (unsigned)dirty);
    assert(!bfpilot_ntfs_image_info(image, 1, &info));
    assert(info.free_bytes > 0 && info.free_bytes < info.volume_bytes &&
           info.free_bytes % info.cluster_bytes == 0);

    struct listing entries = {.image = image, .cancel = 1};
    assert(bfpilot_ntfs_image_list(image, BFNTFS_ROOT, visit, &entries) == -ECANCELED);
    entries = (struct listing){.image = image};
    assert(!bfpilot_ntfs_image_list(image, BFNTFS_ROOT, visit, &entries));
    assert(entries.count == 2 && entries.small.id && entries.large.id &&
           entries.small.id != entries.large.id);
    assert(entries.small.size == 15 && entries.large.size == 1048576);

    struct bfntfs_entry entry;
    assert(!bfpilot_ntfs_image_stat(image, BFNTFS_ROOT, &entry) && entry.kind == BFNTFS_DIRECTORY);
    assert(bfpilot_ntfs_image_list(image, entries.small.id, visit, &entries) == -ENOTDIR);
    assert(!bfpilot_ntfs_image_lookup(image, BFNTFS_ROOT, small_name, sizeof(small_name) - 1,
                                      &entry) && entry.id == entries.small.id);
    assert(bfpilot_ntfs_image_lookup(image, BFNTFS_ROOT, "missing", 7, &entry) == -ENOENT);
    assert(bfpilot_ntfs_image_lookup(image, BFNTFS_ROOT, "a/b", 3, &entry) == -EINVAL);
    assert(!bfpilot_ntfs_image_stat(image, entries.large.id, &entry) && entry.size == 1048576);
    assert(bfpilot_ntfs_image_stat(image, entries.large.id ^ (UINT64_C(1) << 48), &entry) == -ESTALE);

    unsigned char bytes[513];
    assert(bfpilot_ntfs_image_pread(image, BFNTFS_ROOT, 0, bytes, sizeof(bytes)) == -EISDIR);
    assert(bfpilot_ntfs_image_pread(image, entries.small.id, 4, bytes, sizeof(bytes)) == 11);
    assert(!memcmp(bytes, "fixture xyz", 11));
    assert(bfpilot_ntfs_image_pread(image, entries.large.id, 4093, bytes, sizeof(bytes)) ==
           sizeof(bytes));
    for (size_t i = 0; i < sizeof(bytes); ++i)
        assert(bytes[i] == (unsigned char)(4093 + i));
    assert(bfpilot_ntfs_image_pread(image, entries.large.id, 1048575, bytes, sizeof(bytes)) == 1 &&
           bytes[0] == 255);
    assert(bfpilot_ntfs_image_pread(image, entries.large.id, 1048576, bytes, sizeof(bytes)) == 0);
    assert(bfpilot_ntfs_image_pread(image, entries.large.id, 0, bytes, BFNTFS_MAX_READ + 1) ==
           -EINVAL);
    bfpilot_ntfs_image_close(image);
    assert(fcntl(fd, F_GETFD) == -1 && errno == EBADF);
    return info.serial;
}

static void reject_image(const char *path, unsigned sector, unsigned slot, int error) {
    int before[256];
    for (size_t fd = 0; fd < sizeof(before) / sizeof(*before); ++fd)
        before[fd] = fcntl((int)fd, F_GETFD);
    struct bfpilot_ntfs_image *image;
    int rc = bfpilot_ntfs_image_open(path, sector, slot, &image);
    if (rc != error)
        fprintf(stderr, "%s slot %u returned %d, expected %d\n", path, slot, rc, error);
    assert(rc == error && image == NULL);
    assert(owned_fd(before, sizeof(before) / sizeof(*before)) == -1);
}

struct replacement {
    const char *path;
    const char *new_path;
};

static int replace_during_list(void *context, const char *name, size_t length,
                              const struct bfntfs_entry *entry) {
    const struct replacement *change = context;
    assert(name && length && entry->id);
    assert(!rename(change->new_path, change->path));
    return 1;
}

static void stale_images(const char *truncate_path, const char *replace_path,
                         const char *replacement_path, const char *delete_path) {
    struct bfpilot_ntfs_image *image;
    struct bfntfs_info info;
    assert(!bfpilot_ntfs_image_open(truncate_path, 512, 0, &image));
    assert(!truncate(truncate_path, 1024));
    assert(bfpilot_ntfs_image_info(image, 0, &info) == -ESTALE);
    assert(bfpilot_ntfs_image_info(image, 0, &info) == -ESTALE);
    bfpilot_ntfs_image_close(image);
    assert(!bfpilot_ntfs_image_open(replace_path, 512, 0, &image));
    struct replacement change = {replace_path, replacement_path};
    assert(bfpilot_ntfs_image_list(image, BFNTFS_ROOT, replace_during_list, &change) == -ESTALE);
    assert(bfpilot_ntfs_image_info(image, 0, &info) == -ESTALE);
    bfpilot_ntfs_image_close(image);
    assert(!bfpilot_ntfs_image_open(delete_path, 512, 0, &image));
    assert(!unlink(delete_path));
    assert(bfpilot_ntfs_image_info(image, 0, &info) == -ESTALE);
    bfpilot_ntfs_image_close(image);
}

int main(int argc, char **argv) {
    assert(argc == 24);
    uint64_t serial = regular_image(argv[1], 512, 0, 0);
    assert(regular_image(argv[2], 512, 1, 0) == serial);
    assert(regular_image(argv[3], 512, 1, 0) == serial);
    assert(regular_image(argv[4], 512, 0, 1) == serial);
    assert(regular_image(argv[5], 4096, 0, 0));
    puts("PASS raw NTFS, MBR, GPT, dirty and 4096-byte sector images with exact reads");
    assert(regular_image(argv[16], 512, 5, 0) == serial);
    assert(regular_image(argv[16], 512, 6, 0) == serial);
    assert(regular_image(argv[17], 4096, 6, 0));
    assert(regular_image(argv[18], 512, 6, 0) == serial);
    reject_image(argv[16], 512, 1, -ENOTSUP);
    reject_image(argv[16], 512, 7, -ENOENT);
    reject_image(argv[18], 512, 5, -ENOTSUP);
    for (int i = 19; i < argc; ++i)
        reject_image(argv[i], 512, 5, -EINVAL);
    puts("PASS logical partitions, standalone links, mixed types, 4Kn, and invalid EBR chains");
    reject_image("relative", 512, 0, -EINVAL);
    reject_image(argv[1], 1024, 0, -EINVAL);
    reject_image(argv[2], 512, 2, -ENOENT);
    reject_image(argv[3], 512, 2, -ENOENT);
    reject_image(argv[6], 512, 1, -EBADMSG);
    reject_image(argv[7], 512, 1, -EBADMSG);
    reject_image(argv[8], 512, 1, -EINVAL);
    reject_image(argv[9], 512, 1, -EINVAL);
    reject_image(argv[10], 512, 0, -ENOTSUP);
    reject_image(argv[11], 512, 0, -ENOTSUP);
    reject_image("/dev/null", 512, 0, -ENOTSUP);
    puts("PASS malformed partition tables, unsupported input and descriptor cleanup");
    stale_images(argv[12], argv[13], argv[14], argv[15]);
    puts("PASS truncation, replacement during listing and unlink invalidate the session");
}
