#include "ntfs_mount.h"
#include "path_ops.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define GENERATION_BYTES BFPILOT_NTFS_GENERATION_LENGTH

static pthread_once_t mount_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t image_lock = PTHREAD_MUTEX_INITIALIZER;
static struct bfpilot_ntfs_image *image;
static char generation[GENERATION_BYTES + 1];
static int mount_error = -ENODEV;

static int number_setting(const char *name, unsigned fallback, unsigned *out) {
    const char *value = getenv(name);
    *out = fallback;
    if (!value)
        return 0;
    if (*value < '0' || *value > '9')
        return -EINVAL;
    char *end;
    errno = 0;
    unsigned long number = strtoul(value, &end, 10);
    if (*end || errno || number > UINT_MAX)
        return -EINVAL;
    *out = (unsigned)number;
    return 0;
}

static void init_image(void) {
    const char *location = getenv("BFPILOT_NTFS_IMAGE_PATH");
    if (!location || !*location)
        return;
    unsigned sector, partition;
    mount_error = number_setting("BFPILOT_NTFS_IMAGE_SECTOR", 512, &sector);
    if (!mount_error)
        mount_error = number_setting("BFPILOT_NTFS_IMAGE_PARTITION", 0, &partition);
    if (!mount_error)
        mount_error = bfpilot_ntfs_image_open(location, sector, partition, &image);
    if (mount_error)
        return;
    mount_error = bfpilot_ntfs_image_generation(image, generation);
    if (mount_error) {
        bfpilot_ntfs_image_close(image);
        image = NULL;
    }
}

static const char *after_root(const char *path) {
    return bfpilot_ntfs_path(path) ? path + sizeof(BFPILOT_NTFS_IMAGE_ROOT) - 1 : NULL;
}

size_t bfpilot_ntfs_root_length(const char *path, int member) {
    const char *suffix = path ? after_root(path) : NULL;
    if (!suffix || *suffix++ != '/')
        return 0;
    if (strspn(suffix, "0123456789abcdef") != GENERATION_BYTES)
        return 0;
    const char *root_end = suffix + GENERATION_BYTES;
    if (!*root_end)
        return member ? 0 : (size_t)(root_end - path);
    for (const char *part = root_end; *part;) {
        if (*part++ != '/')
            return 0;
        if (!*part)
            return member ? 0 : (size_t)(root_end - path);
        const char *end = strchr(part, '/');
        size_t length = end ? (size_t)(end - part) : strlen(part);
        if (!length || (length == 1 && part[0] == '.') ||
            (length == 2 && part[0] == '.' && part[1] == '.'))
            return 0;
        for (size_t i = 0; i < length; ++i)
            if ((unsigned char)part[i] < 0x20 || part[i] == 0x7f)
                return 0;
        part += length;
    }
    return (size_t)(root_end - path);
}

int bfpilot_ntfs_mount_status(void) {
    pthread_once(&mount_once, init_image);
    return mount_error;
}

int bfpilot_ntfs_mount_root(char out[GENERATION_BYTES + 1], struct bfntfs_entry *entry) {
    int rc = bfpilot_ntfs_mount_status();
    if (rc)
        return rc;
    pthread_mutex_lock(&image_lock);
    rc = bfpilot_ntfs_image_stat(image, BFNTFS_ROOT, entry);
    if (!rc)
        memcpy(out, generation, sizeof(generation));
    pthread_mutex_unlock(&image_lock);
    return rc;
}

/* Caller holds image_lock. Every intermediate entry is opened by sequence-
 * numbered identity to keep reparse points and stale IDs out of the walk. */
static int resolve(const char *path, struct bfntfs_entry *out) {
    if (*path != '/')
        return -EINVAL;
    const char *next = strchr(++path, '/');
    size_t length = next ? (size_t)(next - path) : strlen(path);
    if (length != GENERATION_BYTES || strspn(path, "0123456789abcdef") != length)
        return -EINVAL;
    if (memcmp(path, generation, GENERATION_BYTES))
        return -ESTALE;
    uint64_t id = BFNTFS_ROOT;
    while (next && next[1]) {
        path = next + 1;
        next = strchr(path, '/');
        length = next ? (size_t)(next - path) : strlen(path);
        int rc = bfpilot_ntfs_image_lookup(image, id, path, length, out);
        if (rc)
            return rc;
        id = out->id;
    }
    return bfpilot_ntfs_image_stat(image, id, out);
}

int bfpilot_ntfs_resolve(const char *path, struct bfntfs_entry *entry) {
    if (!bfpilot_ntfs_root_length(path, 0))
        return -EINVAL;
    int rc = bfpilot_ntfs_mount_status();
    if (rc)
        return rc;
    pthread_mutex_lock(&image_lock);
    rc = resolve(after_root(path), entry);
    pthread_mutex_unlock(&image_lock);
    return rc;
}

int bfpilot_ntfs_stat_entry(uint64_t id, struct bfntfs_entry *entry) {
    pthread_mutex_lock(&image_lock);
    int rc = bfpilot_ntfs_image_stat(image, id, entry);
    pthread_mutex_unlock(&image_lock);
    return rc;
}

int bfpilot_ntfs_list_entries(uint64_t id, bfntfs_visit visit, void *context) {
    pthread_mutex_lock(&image_lock);
    int rc = bfpilot_ntfs_image_list(image, id, visit, context);
    pthread_mutex_unlock(&image_lock);
    return rc;
}

ssize_t bfpilot_ntfs_read_entry(uint64_t id, uint64_t offset, void *buf, size_t size) {
    size_t want = size < BFNTFS_MAX_READ ? size : BFNTFS_MAX_READ;
    pthread_mutex_lock(&image_lock);
    ssize_t got = bfpilot_ntfs_image_pread(image, id, offset, buf, want);
    pthread_mutex_unlock(&image_lock);
    return got;
}
