#include "ntfs_mount.h"
#include "path_ops.h"
#include "pkg_source_journal.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define GENERATION_BYTES BFPILOT_NTFS_GENERATION_LENGTH

static pthread_mutex_t image_lock = PTHREAD_MUTEX_INITIALIZER;
static struct bfpilot_ntfs_image *image;
static char generation[GENERATION_BYTES + 1];
static struct bfntfs_info cached_space;
static int space_cached;
static int space_scanning;
struct bfpilot_ntfs_lease {
    struct bfpilot_ntfs_lease *next;
    char generation[GENERATION_BYTES + 1];
    size_t readers;
    int fd;
};
static struct bfpilot_ntfs_lease *leases;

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

static int open_image(struct bfpilot_ntfs_image **out, char identity[GENERATION_BYTES + 1]) {
    const char *location = getenv("BFPILOT_NTFS_IMAGE_PATH");
    if (!location || !*location)
        return -ENODEV;
    unsigned sector, partition;
    int rc = number_setting("BFPILOT_NTFS_IMAGE_SECTOR", 512, &sector);
    if (!rc)
        rc = number_setting("BFPILOT_NTFS_IMAGE_PARTITION", 0, &partition);
    struct bfpilot_ntfs_image *opened = NULL;
    if (!rc)
        rc = bfpilot_ntfs_image_open(location, sector, partition, &opened);
    if (!rc)
        rc = bfpilot_ntfs_image_generation(opened, identity);
    if (rc) {
        bfpilot_ntfs_image_close(opened);
        return rc == -ENOENT ? -ENODEV : -EIO;
    }
    *out = opened;
    return 0;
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

/* Caller holds image_lock. Never replace a reachable mounted image. */
static int refresh_image(void) {
    if (image && !bfpilot_ntfs_image_check(image))
        return 0;
    bfpilot_ntfs_image_close(image);
    image = NULL;
    space_cached = 0;
    return open_image(&image, generation);
}

int bfpilot_ntfs_mount_root(char out[GENERATION_BYTES + 1], struct bfntfs_entry *entry) {
    pthread_mutex_lock(&image_lock);
    int rc = refresh_image();
    if (!rc)
        rc = bfpilot_ntfs_image_stat(image, BFNTFS_ROOT, entry);
    if (!rc)
        memcpy(out, generation, sizeof(generation));
    pthread_mutex_unlock(&image_lock);
    return rc;
}

/* Caller holds image_lock. This check never changes the selected image. */
static int match_generation(const char *path) {
    const char *suffix = after_root(path);
    if (!suffix || *suffix++ != '/' ||
        strspn(suffix, "0123456789abcdef") != GENERATION_BYTES ||
        (suffix[GENERATION_BYTES] && suffix[GENERATION_BYTES] != '/'))
        return -EINVAL;
    return image && !memcmp(suffix, generation, GENERATION_BYTES) ? 0 : -ESTALE;
}

/* An independent reader may need to open the requested generation first. */
static int select_generation(const char *path) {
    int rc = match_generation(path);
    if (rc == -ESTALE) {
        int had_image = image != NULL;
        rc = refresh_image();
        if (!rc)
            rc = match_generation(path);
        else if (had_image)
            rc = -ESTALE;
    }
    return rc;
}

int bfpilot_ntfs_lease_acquire(const char *path, struct bfpilot_ntfs_lease **out) {
    if (!out)
        return -EINVAL;
    *out = NULL;
    if (!bfpilot_ntfs_root_length(path, 0))
        return -EINVAL;
    pthread_mutex_lock(&image_lock);
    int rc = select_generation(path);
    if (!rc)
        rc = bfpilot_ntfs_image_check(image);
    struct bfpilot_ntfs_lease *lease = NULL;
    if (!rc) {
        lease = leases;
        while (lease && strcmp(lease->generation, generation))
            lease = lease->next;
        if (!lease) {
            lease = calloc(1, sizeof(*lease));
            if (!lease) {
                rc = -ENOMEM;
            } else {
                rc = bfpilot_ntfs_image_read_lease(image, &lease->fd);
                if (rc) {
                    free(lease);
                } else {
                    memcpy(lease->generation, generation, sizeof(generation));
                    lease->next = leases;
                    leases = lease;
                }
            }
        }
    }
    if (!rc) {
        lease->readers++;
        *out = lease;
    }
    pthread_mutex_unlock(&image_lock);
    return rc;
}

void bfpilot_ntfs_lease_release(struct bfpilot_ntfs_lease *lease) {
    if (!lease)
        return;
    pthread_mutex_lock(&image_lock);
    if (!--lease->readers) {
        struct bfpilot_ntfs_lease **link = &leases;
        while (*link != lease)
            link = &(*link)->next;
        *link = lease->next;
        if (lease->fd >= 0)
            close(lease->fd);
        free(lease);
    }
    pthread_mutex_unlock(&image_lock);
}

int bfpilot_ntfs_mount_space(const char *path, struct bfntfs_info *out) {
    pthread_mutex_lock(&image_lock);
    int rc = match_generation(path);
    if (!rc)
        rc = bfpilot_ntfs_image_check(image);
    if (rc || space_cached || space_scanning) {
        if (!rc && space_cached)
            *out = cached_space;
        else if (!rc)
            rc = -EAGAIN;
        pthread_mutex_unlock(&image_lock);
        return rc;
    }
    space_scanning = 1;
    pthread_mutex_unlock(&image_lock);

    /* Scan through a separate reader so browsing and downloads can continue. */
    struct bfpilot_ntfs_image *reader = NULL;
    char identity[GENERATION_BYTES + 1];
    rc = open_image(&reader, identity);
    if (!rc && memcmp(identity, path + sizeof(BFPILOT_NTFS_IMAGE_ROOT), GENERATION_BYTES))
        rc = -ESTALE;
    if (!rc)
        rc = bfpilot_ntfs_image_info(reader, 1, out);
    bfpilot_ntfs_image_close(reader);

    pthread_mutex_lock(&image_lock);
    if (match_generation(path) || bfpilot_ntfs_image_check(image))
        rc = -ESTALE;
    if (!rc) {
        cached_space = *out;
        space_cached = 1;
    }
    space_scanning = 0;
    pthread_mutex_unlock(&image_lock);
    return rc;
}

/* Every intermediate entry is opened by sequence-numbered identity to keep
 * reparse points and stale IDs out of the walk. */
static int resolve(const char *next, struct bfntfs_entry *out) {
    uint64_t id = BFNTFS_ROOT;
    while (next && *next && next[1]) {
        const char *path = next + 1;
        next = strchr(path, '/');
        size_t length = next ? (size_t)(next - path) : strlen(path);
        int rc = bfpilot_ntfs_image_lookup(image, id, path, length, out);
        if (rc)
            return rc;
        id = out->id;
    }
    return bfpilot_ntfs_image_stat(image, id, out);
}

int bfpilot_ntfs_resolve(const char *path, struct bfntfs_entry *entry) {
    size_t length = bfpilot_ntfs_root_length(path, 0);
    if (!length || !entry)
        return -EINVAL;
    pthread_mutex_lock(&image_lock);
    int rc = select_generation(path);
    if (!rc)
        rc = resolve(path + length, entry);
    pthread_mutex_unlock(&image_lock);
    return rc;
}

int bfpilot_ntfs_folder_creation_enabled(void) {
    const char *enabled = getenv("BFPILOT_NTFS_IMAGE_WRITABLE");
    return enabled && !strcmp(enabled, "1");
}

static int check_package_sources(const void *root) {
    return bfps_journal_check_image(BFPILOT_PKG_SOURCE_DIRECTORY, root,
                                    sizeof(BFPILOT_NTFS_IMAGE_ROOT) + GENERATION_BYTES);
}

static void describe_mkdir(struct bfpilot_ntfs_mkdir_detail *detail) {
    struct stat st;
    detail->euid = (long)geteuid();
    detail->image_uid = -1;
    detail->image_mode = 0;
    if (image)
        bfpilot_ntfs_image_owner(image, &detail->image_uid, &detail->image_mode);
    detail->registry_errno = lstat(BFPILOT_PKG_SOURCE_DIRECTORY, &st) ? errno : 0;
    detail->registry_uid = detail->registry_errno ? -1 : (long)st.st_uid;
    detail->registry_mode = detail->registry_errno ? 0 : (unsigned)st.st_mode;
}

int bfpilot_ntfs_mkdir(const char *path, char next_generation[GENERATION_BYTES + 1],
                       struct bfpilot_ntfs_mkdir_detail *detail) {
    next_generation[0] = 0;
    memset(detail, 0, sizeof(*detail));
    detail->stage = "request";
    if (!bfpilot_ntfs_folder_creation_enabled())
        return -EROFS;
    size_t root = bfpilot_ntfs_root_length(path, 1);
    if (!root)
        return -EINVAL;
    const char *slash = strrchr(path, '/');
    char parent[1024];
    size_t length = (size_t)(slash - path);
    if (length >= sizeof(parent))
        return -ENAMETOOLONG;
    memcpy(parent, path, length);
    parent[length] = 0;

    time_t now = time(NULL);
    const uint64_t epoch = UINT64_C(11644473600);
    const uint64_t units = UINT64_C(10000000);
    if (now < 0 || (uint64_t)now > UINT64_MAX / units - epoch)
        return -EIO;
    uint64_t timestamp = ((uint64_t)now + epoch) * units;
    pthread_mutex_lock(&image_lock);
    int rc = select_generation(path);
    struct bfntfs_entry entry;
    if (!rc)
        rc = resolve(parent + root, &entry);
    if (!rc && entry.kind != BFNTFS_DIRECTORY)
        rc = -ENOTDIR;
    detail->stage = rc ? "resolve-parent" : "";
    if (!rc) {
        rc = bfpilot_ntfs_image_mkdir(image, entry.id, slash + 1, strlen(slash + 1), timestamp,
                                     check_package_sources, parent, next_generation);
        detail->stage = bfpilot_ntfs_image_mkdir_stage();
    }
    describe_mkdir(detail);
    pthread_mutex_unlock(&image_lock);
    return rc;
}

int bfpilot_ntfs_stat_entry(const char *path, uint64_t id, struct bfntfs_entry *entry) {
    pthread_mutex_lock(&image_lock);
    int rc = match_generation(path);
    if (!rc)
        rc = bfpilot_ntfs_image_stat(image, id, entry);
    pthread_mutex_unlock(&image_lock);
    return rc;
}

int bfpilot_ntfs_list_entries(const char *path, uint64_t id, bfntfs_visit visit, void *context) {
    pthread_mutex_lock(&image_lock);
    int rc = match_generation(path);
    if (!rc)
        rc = bfpilot_ntfs_image_list(image, id, visit, context);
    pthread_mutex_unlock(&image_lock);
    return rc;
}

ssize_t bfpilot_ntfs_read_entry(const char *path, uint64_t id, uint64_t offset, void *buf, size_t size) {
    size_t want = size < BFNTFS_MAX_READ ? size : BFNTFS_MAX_READ;
    pthread_mutex_lock(&image_lock);
    ssize_t got = match_generation(path);
    if (!got)
        got = bfpilot_ntfs_image_pread(image, id, offset, buf, want);
    pthread_mutex_unlock(&image_lock);
    return got;
}
