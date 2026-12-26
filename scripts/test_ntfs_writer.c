#define _POSIX_C_SOURCE 200809L
#include "ntfs_image.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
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

struct pattern {
    uint64_t offset, cancel_at;
    int fail;
};

/* Deterministic content: byte i is (i * 7 + i / 4093) mod 251. */
static unsigned char pattern_byte(uint64_t i) {
    return (unsigned char)((i * 7 + i / 4093) % 251);
}

static ptrdiff_t fill_pattern(void *ctx, void *data, size_t size) {
    struct pattern *p = ctx;
    if (p->cancel_at && p->offset >= p->cancel_at)
        return -1;
    if (p->fail && p->offset >= (uint64_t)p->fail)
        return -2;
    /* Short, uneven chunks exercise partial fills. */
    size_t n = size > 300001 ? 300001 : size;
    for (size_t i = 0; i < n; i++)
        ((unsigned char *)data)[i] = pattern_byte(p->offset + i);
    p->offset += n;
    return (ptrdiff_t)n;
}

static void expect_pattern(struct bfpilot_ntfs_image *reader, uint64_t id, uint64_t total) {
    static unsigned char buffer[BFNTFS_MAX_READ];
    uint64_t at = 0;
    while (at < total) {
        ssize_t got = bfpilot_ntfs_image_pread(reader, id, at, buffer, sizeof(buffer));
        assert(got > 0);
        for (ssize_t i = 0; i < got; i++)
            assert(buffer[i] == pattern_byte(at + (uint64_t)i));
        at += (uint64_t)got;
    }
    assert(at == total && bfpilot_ntfs_image_pread(reader, id, at, buffer, 1) == 0);
}

static struct bfpilot_ntfs_image *reopen(struct bfpilot_ntfs_image *reader, const char *path) {
    bfpilot_ntfs_image_close(reader);
    assert(!bfpilot_ntfs_image_open(path, 512, 0, &reader));
    return reader;
}

static int refuse(const void *ctx) {
    (void)ctx;
    return -EBUSY;
}

static int create(struct bfpilot_ntfs_image *reader, uint64_t parent, const char *name,
                  uint64_t total, struct pattern *p, uint64_t victim, uint64_t *id) {
    const char *staged = ".bfpilot-upload.part";
    struct bfpilot_ntfs_file_source source = {total, fill_pattern, p, 0};
    return bfpilot_ntfs_image_create_file(reader, parent, staged, strlen(staged), name, strlen(name),
                                         UINT64_C(133485408000000000), &source, victim,
                                         NULL, NULL, id, NULL);
}

static void test_file_ops(const char *path) {
    struct bfpilot_ntfs_image *reader;
    struct bfntfs_entry entry, folder;
    struct bfntfs_info before, after;
    uint64_t id = 0;
    assert(!bfpilot_ntfs_image_open(path, 512, 0, &reader));
    assert(!bfpilot_ntfs_image_info(reader, 1, &before));

    /* Empty, small and multi-megabyte files with uneven fills. */
    const uint64_t sizes[] = {0, 1, 4093, 5u * 1024u * 1024u + 17u};
    const char *names[] = {"empty.bin", "one.bin", "small.bin", "Grand fichier 収.bin"};
    for (unsigned i = 0; i < 4; i++) {
        struct pattern p = {0};
        assert(!create(reader, BFNTFS_ROOT, names[i], sizes[i], &p, 0, &id));
        reader = reopen(reader, path);
        assert(!bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, names[i], strlen(names[i]), &entry));
        assert(entry.kind == BFNTFS_FILE && entry.size == sizes[i] && entry.id == id);
        expect_pattern(reader, entry.id, sizes[i]);
    }
    const char *big = names[3];
    assert(!bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, big, strlen(big), &entry));
    uint64_t big_id = entry.id;

    /* Existing names, cancellation, source failure and a refusing guard
     * leave the target and staging name absent or unchanged. */
    struct pattern p = {0};
    assert(create(reader, BFNTFS_ROOT, "SMALL.BIN", 10, &p, 0, &id) == -EEXIST);
    reader = reopen(reader, path);
    p = (struct pattern){.cancel_at = 2u * 1024u * 1024u};
    assert(create(reader, BFNTFS_ROOT, "cancelled.bin", 4u * 1024u * 1024u, &p, 0, &id) == -ECANCELED);
    reader = reopen(reader, path);
    p = (struct pattern){.fail = 700000};
    assert(create(reader, BFNTFS_ROOT, "failed.bin", 2u * 1024u * 1024u, &p, 0, &id) == -EINVAL);
    reader = reopen(reader, path);
    p = (struct pattern){0};
    {
        const char *staged = ".bfpilot-upload.part";
        struct bfpilot_ntfs_file_source source = {10, fill_pattern, &p, 0};
        assert(bfpilot_ntfs_image_create_file(reader, BFNTFS_ROOT, staged, strlen(staged), "guard.bin", 9,
                                             1, &source, 0, refuse, NULL, &id, NULL) == -EBUSY);
        assert(p.offset == 0);
    }
    const char *absent[] = {"cancelled.bin", "failed.bin", "guard.bin", ".bfpilot-upload.part"};
    for (unsigned i = 0; i < 4; i++)
        assert(bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, absent[i], strlen(absent[i]), &entry) == -ENOENT);
    assert(!bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, "small.bin", 9, &entry) && entry.size == 4093);

    /* Overwrite replaces the old entry atomically. */
    assert(!bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, "small.bin", 9, &entry));
    p = (struct pattern){0};
    assert(!create(reader, BFNTFS_ROOT, "small.bin", 3u * 1024u * 1024u, &p, entry.id, &id));
    reader = reopen(reader, path);
    assert(!bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, "small.bin", 9, &entry));
    assert(entry.id == id && entry.size == 3u * 1024u * 1024u);
    expect_pattern(reader, entry.id, entry.size);

    /* Rename within the root and move into a folder. */
    const char *folder_name = "Dossier";
    assert(!bfpilot_ntfs_image_mkdir(reader, BFNTFS_ROOT, folder_name, strlen(folder_name), 1, NULL, NULL, NULL));
    reader = reopen(reader, path);
    assert(!bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, folder_name, strlen(folder_name), &folder));
    const char *renamed = "renamed.bin";
    int collision = bfpilot_ntfs_image_rename(reader, BFNTFS_ROOT, big_id, big, strlen(big), BFNTFS_ROOT,
                                              "one.bin", 7, NULL, NULL, NULL);
    if (collision != -EEXIST) fprintf(stderr, "rename collision returned %d (%s)\n", collision, strerror(-collision));
    assert(collision == -EEXIST);
    reader = reopen(reader, path);
    assert(!bfpilot_ntfs_image_rename(reader, BFNTFS_ROOT, big_id, big, strlen(big), BFNTFS_ROOT,
                                     renamed, strlen(renamed), NULL, NULL, NULL));
    reader = reopen(reader, path);
    assert(bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, big, strlen(big), &entry) == -ENOENT);
    assert(!bfpilot_ntfs_image_rename(reader, BFNTFS_ROOT, big_id, renamed, strlen(renamed), folder.id,
                                     renamed, strlen(renamed), NULL, NULL, NULL));
    reader = reopen(reader, path);
    assert(!bfpilot_ntfs_image_lookup(reader, folder.id, renamed, strlen(renamed), &entry));
    assert(entry.id == big_id);
    expect_pattern(reader, entry.id, sizes[3]);

    /* A folder with content cannot be removed; files and then the empty
     * folder can, and their space returns. */
    assert(bfpilot_ntfs_image_remove(reader, BFNTFS_ROOT, folder_name, strlen(folder_name), folder.id,
                                    NULL, NULL, NULL) != 0);
    reader = reopen(reader, path);
    assert(!bfpilot_ntfs_image_remove(reader, folder.id, renamed, strlen(renamed), big_id, NULL, NULL, NULL));
    reader = reopen(reader, path);
    assert(!bfpilot_ntfs_image_remove(reader, BFNTFS_ROOT, folder_name, strlen(folder_name), folder.id,
                                     NULL, NULL, NULL));
    reader = reopen(reader, path);
    const char *rest[] = {"empty.bin", "one.bin", "small.bin"};
    for (unsigned i = 0; i < 3; i++) {
        assert(!bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, rest[i], strlen(rest[i]), &entry));
        assert(!bfpilot_ntfs_image_remove(reader, BFNTFS_ROOT, rest[i], strlen(rest[i]), entry.id,
                                         NULL, NULL, NULL));
        reader = reopen(reader, path);
    }
    assert(bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, folder_name, strlen(folder_name), &entry) == -ENOENT);
    assert(!bfpilot_ntfs_image_info(reader, 1, &after));
    assert(after.free_bytes == before.free_bytes && !after.dirty);
    /* A coarse filesystem clock: pin the image's modification time ahead
     * with whole seconds, so the next write's own timestamp does not move
     * past it. The writer must still publish a new, later identity. */
    {
        char first[BFPILOT_NTFS_GENERATION_LENGTH + 1], second[BFPILOT_NTFS_GENERATION_LENGTH + 1];
        struct stat st;
        assert(!stat(path, &st));
        struct timespec ahead[2] = {{0, UTIME_OMIT}, {st.st_mtim.tv_sec + 100, 0}};
        assert(!utimensat(AT_FDCWD, path, ahead, 0));
        reader = reopen(reader, path);
        assert(!bfpilot_ntfs_image_generation(reader, first));
        assert(!bfpilot_ntfs_image_mkdir(reader, BFNTFS_ROOT, "Clock", 5, 1, NULL, NULL, second));
        assert(strcmp(first, second));
        assert(!stat(path, &st) && st.st_mtim.tv_sec == ahead[1].tv_sec + 1 && st.st_mtim.tv_nsec == 0);
        reader = reopen(reader, path);
        assert(!bfpilot_ntfs_image_lookup(reader, BFNTFS_ROOT, "Clock", 5, &entry));
        assert(!bfpilot_ntfs_image_remove(reader, BFNTFS_ROOT, "Clock", 5, entry.id, NULL, NULL, NULL));
        reader = reopen(reader, path);
    }
    /* Leave one known file for the independent NTFS-3G readback. */
    p = (struct pattern){0};
    assert(!create(reader, BFNTFS_ROOT, "kept.bin", 1234567, &p, 0, &id));
    bfpilot_ntfs_image_close(reader);
}

/* A damaged size of the $MFT bitmap must be refused. It used to overflow and
 * end the whole program. */
struct memory {
    unsigned char *bytes;
    uint64_t length;
};

static int memory_read(void *ctx, uint64_t at, void *data, size_t size) {
    const struct memory *m = ctx;
    if (at > m->length || size > m->length - at) return -1;
    memcpy(data, m->bytes + at, size);
    return 0;
}

static void test_damaged_bitmap(const char *path, void *work) {
    int fd = open(path, O_RDONLY);
    struct stat st;
    assert(fd >= 0 && !fstat(fd, &st));
    struct memory m = {malloc((size_t)st.st_size), (uint64_t)st.st_size};
    assert(m.bytes && pread(fd, m.bytes, (size_t)st.st_size, 0) == st.st_size && !close(fd));
    struct bfntfs_source source = {&m, memory_read, m.length};
    uint64_t cluster = (uint64_t)(m.bytes[11] | m.bytes[12] << 8) * m.bytes[13], lcn = 0;
    memcpy(&lcn, m.bytes + 48, sizeof(lcn));
    unsigned char *record = m.bytes + lcn * cluster;
    assert(!memcmp(record, "FILE", 4));
    unsigned char *attr = record + (record[20] | record[21] << 8);
    while (attr[0] != 0xb0) {
        assert(attr[0] != 0xff);
        attr += attr[4] | attr[5] << 8;
    }
    assert(attr[8] == 1);
    attr[0x30 + 7] = 0x20; /* data size of 2^61 bytes */
    attr[0x28 + 7] = 0x20;
    uint32_t stage = 0;
    int rc = bfntfs_check_write(&source, work, BFNTFS_WRITE_WORKSPACE_BYTES, &stage);
    assert(rc != BFNTFS_OK);
    free(m.bytes);
}

int main(int argc, char **argv) {
    assert(argc == 8);
    void *work = malloc(BFNTFS_WRITE_WORKSPACE_BYTES);
    assert(work);
    test_damaged_bitmap(argv[5], work);
    run(argv[1], 1, 0, work);
    run(argv[2], 0, 0, work);
    run(argv[3], 0, 0, work);
    run(argv[4], 0, 1, work);
    test_image_guard(argv[5], 0);
    test_image_guard(argv[6], 6);
    test_file_ops(argv[7]);
    free(work);
    puts("PASS NTFS folder creation, ACL inheritance path, dirty and hibernated refusal, and interrupted flush");
    puts("PASS NTFS file create/overwrite/cancel/failure/guard, rename, move, remove and space return");
}
