#define _POSIX_C_SOURCE 200809L
#include "ntfs_image.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

struct image {
    int fd;
    unsigned writes;
    unsigned flushes;
    int fail_flush;
};

static int read_at(void *ctx, uint64_t at, void *data, size_t size) {
    struct image *image = ctx;
    return pread(image->fd, data, size, (off_t)at) == (ssize_t)size ? 0 : -1;
}

static int write_at(void *ctx, uint64_t at, const void *data, size_t size) {
    struct image *image = ctx;
    ++image->writes;
    return pwrite(image->fd, data, size, (off_t)at) == (ssize_t)size ? 0 : -1;
}

static int flush(void *ctx) {
    struct image *image = ctx;
    ++image->flushes;
    return image->fail_flush ? -1 : fsync(image->fd);
}

static int mkdir_at(const struct bfntfs_write_source *source, void *work, uint64_t parent,
                    const char *name) {
    return bfntfs_mkdir(source, work, BFNTFS_WRITE_WORKSPACE_BYTES, parent,
                       name, strlen(name), UINT64_C(133485408000000000));
}

static void check_seed(const struct bfntfs_source *source, void *work) {
    struct bfntfs_entry item;
    const char *name = "Résumé.txt";
    assert(!bfntfs_lookup(source, work, BFNTFS_WORKSPACE_BYTES, BFNTFS_ROOT,
                          name, strlen(name), &item));
    char output[15];
    size_t used = 0;
    assert(!bfntfs_pread(source, work, BFNTFS_WORKSPACE_BYTES, item.id, 0,
                         output, sizeof(output), &used));
    assert(used == sizeof(output) && !memcmp(output, "abc fixture xyz", sizeof(output)));
}

static void run(const char *path, int clean, int fail_flush, void *work) {
    struct image image = {.fd = open(path, O_RDWR), .fail_flush = fail_flush};
    struct stat st;
    assert(image.fd >= 0 && !fstat(image.fd, &st));
    struct bfntfs_write_source backing = {{&image, read_at, (uint64_t)st.st_size}, write_at, flush};
    const struct bfntfs_source *source = &backing.source;
    assert(mkdir_at(&backing, work, BFNTFS_ROOT, "bad:name") == BFNTFS_ARGUMENT);
    assert(mkdir_at(&backing, work, BFNTFS_ROOT, "CON") == BFNTFS_ARGUMENT);
    assert(!image.writes && !image.flushes);
    int rc = mkdir_at(&backing, work, BFNTFS_ROOT, "Équipe");
    if (clean) {
        if (rc) fprintf(stderr, "mkdir returned status %d\n", rc);
        assert(rc == BFNTFS_OK && image.writes && image.flushes);
        struct bfntfs_entry item;
        assert(!bfntfs_lookup(source, work, BFNTFS_WORKSPACE_BYTES, BFNTFS_ROOT,
                              "Équipe", strlen("Équipe"), &item));
        assert(item.kind == BFNTFS_DIRECTORY);
        assert(mkdir_at(&backing, work, item.id, "資料") == BFNTFS_OK);
        assert(mkdir_at(&backing, work, BFNTFS_ROOT, "équipe") == BFNTFS_EXISTS);
        struct bfntfs_info info;
        assert(!bfntfs_volume(source, work, BFNTFS_WORKSPACE_BYTES, 0, &info) && !info.dirty);
    } else if (fail_flush) {
        assert(rc == BFNTFS_IO && image.writes == 1 && image.flushes == 1);
    } else {
        assert(rc != BFNTFS_OK && !image.writes && !image.flushes);
    }
    check_seed(source, work);
    assert(!close(image.fd));
}

static void test_image_guard(const char *path, unsigned partition) {
    struct bfpilot_ntfs_image *reader;
    assert(!bfpilot_ntfs_image_open(path, 512, partition, &reader));
    int other = open(path, O_RDONLY);
    assert(other >= 0 && !flock(other, LOCK_SH | LOCK_NB));
    const char *folder = "Safe Folder";
    uint64_t timestamp = UINT64_C(133485408000000000);
    assert(bfpilot_ntfs_image_mkdir(reader, BFNTFS_ROOT, folder, strlen(folder), timestamp,
                                  NULL, NULL, NULL) == -EBUSY);
    assert(!flock(other, LOCK_EX | LOCK_NB));
    struct bfntfs_entry entry;
    assert(bfpilot_ntfs_image_stat(reader, BFNTFS_ROOT, &entry) == -EBUSY);
    assert(!close(other));
    assert(bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, folder, strlen(folder), &entry) == -ENOENT);
    assert(!bfpilot_ntfs_image_mkdir(reader, BFNTFS_ROOT, folder, strlen(folder), timestamp,
                                   NULL, NULL, NULL));
    assert(bfpilot_ntfs_image_stat(reader, BFNTFS_ROOT, &entry) == -ESTALE);
    bfpilot_ntfs_image_close(reader);
    assert(!bfpilot_ntfs_image_open(path, 512, partition, &reader));
    assert(!bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, folder, strlen(folder), &entry));
    assert(entry.kind == BFNTFS_DIRECTORY);
    bfpilot_ntfs_image_close(reader);
}

int main(int argc, char **argv) {
    assert(argc == 7);
    void *work = malloc(BFNTFS_WRITE_WORKSPACE_BYTES);
    assert(work);
    run(argv[1], 1, 0, work);
    run(argv[2], 0, 0, work);
    run(argv[3], 0, 0, work);
    run(argv[4], 0, 1, work);
    test_image_guard(argv[5], 0);
    test_image_guard(argv[6], 6);
    free(work);
    puts("PASS NTFS folder creation, ACL inheritance path, dirty and hibernated refusal, and interrupted flush");
}
