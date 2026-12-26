#include "ntfs_mount.h"
#include "diag.h"
#if defined(BFPILOT_WEB_PORT) && !defined(__linux__)
#include "platform.h"
#endif
#include "path_ops.h"
#include "paths.h"
#include "pkg_source_journal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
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

/* The volume comes from the test environment or from the saved selection
 * that the main process and the package-source helper both read. */
struct volume_setting {
    char path[1024];
    unsigned sector, partition;
    int writable;
};

static const char *selection_file(void) {
    const char *override = getenv("BFPILOT_NTFS_SELECTION_FILE");
    return override && *override ? override : BFPILOT_DATA_DIR "/ntfs-volume.conf";
}

static int read_selection(struct volume_setting *out) {
    int fd = open(selection_file(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return errno == ENOENT ? -ENODEV : -errno;
    struct stat st;
    char text[1200];
    int rc = fstat(fd, &st) ? -errno : 0;
    if (!rc && (!S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size <= 0 ||
                st.st_size >= (off_t)sizeof(text)))
        rc = -EINVAL;
    ssize_t n = rc ? 0 : read(fd, text, sizeof(text));
    if (!rc && n != st.st_size)
        rc = n < 0 ? -errno : -EIO;
    if (close(fd) && !rc)
        rc = -errno;
    if (rc)
        return rc;
    text[n] = 0;
    if (n < 9 || memcmp(text, "BFNTFS1\n/", 9) || memchr(text, 0, (size_t)n))
        return -EINVAL;
    char *path = text + 8, *end = strchr(path, '\n');
    if (!end || (size_t)(end - path) >= sizeof(out->path))
        return -EINVAL;
    *end++ = 0;
    if (!bfpilot_path_is_safe(path) || bfpilot_ntfs_path(path))
        return -EINVAL;
    /* Only the exact format written below can enable writes. */
    if (sscanf(end, "%4u %3u %1d", &out->sector, &out->partition, &out->writable) != 3 ||
        (out->sector != 512 && out->sector != 4096) || out->partition >= 128 ||
        (out->writable != 0 && out->writable != 1))
        return -EINVAL;
    char canonical[32];
    snprintf(canonical, sizeof(canonical), "%u %u %d\n", out->sector, out->partition, out->writable);
    if (strcmp(end, canonical))
        return -EINVAL;
    strcpy(out->path, path);
    return 0;
}

static int volume_setting(struct volume_setting *out) {
    memset(out, 0, sizeof(*out));
    const char *location = getenv("BFPILOT_NTFS_IMAGE_PATH");
    if (!location || !*location)
        return read_selection(out);
    if (strlen(location) >= sizeof(out->path))
        return -ENAMETOOLONG;
    strcpy(out->path, location);
    int rc = number_setting("BFPILOT_NTFS_IMAGE_SECTOR", 512, &out->sector);
    if (!rc)
        rc = number_setting("BFPILOT_NTFS_IMAGE_PARTITION", 0, &out->partition);
    const char *enabled = getenv("BFPILOT_NTFS_IMAGE_WRITABLE");
    out->writable = enabled && !strcmp(enabled, "1");
    return rc;
}

static char opened_path[1024];
static unsigned opened_sector, opened_partition;

/* One selected volume, plus three previous physical readers. Only the selected
 * volume can be written or supplied to an independent package worker. The
 * saved setting never contains these session-only readers. All access to the
 * table and handles is serialized by image_lock. */
#define EXTRA_READERS 3
struct previous_drive {
    struct bfpilot_ntfs_image *reader;
    char generation[GENERATION_BYTES + 1];
    char path[64];
    unsigned partition;
};
static struct previous_drive previous[EXTRA_READERS];

static void forget_reader(struct previous_drive *slot) {
    bfpilot_ntfs_image_close(slot->reader);
    *slot = (struct previous_drive){0};
}

static void forget_all(void) {
    for (unsigned i = 0; i < EXTRA_READERS; i++)
        forget_reader(&previous[i]);
}

/* Called after the new selection is committed and with no active leases. */
static void switch_reader(const char *path, unsigned partition) {
    if (!path || !bfpilot_ntfs_drive_path(path) || bfpilot_ntfs_drive_writable(image)) {
        forget_all();
        return;
    }
    unsigned keep = 0;
    for (unsigned i = 0; i < EXTRA_READERS; i++) {
        struct previous_drive *slot = &previous[i];
        if (!slot->reader) continue;
        if ((!strcmp(slot->path, path) && slot->partition == partition) ||
            bfpilot_ntfs_image_check(slot->reader)) {
            forget_reader(slot);
            continue;
        }
        if (keep != i) {
            previous[keep] = *slot;
            *slot = (struct previous_drive){0};
        }
        keep++;
    }
    if (!image || !bfpilot_ntfs_drive_path(opened_path) ||
        (!strcmp(opened_path, path) && opened_partition == partition) ||
        strlen(opened_path) >= sizeof(previous[0].path) || bfpilot_ntfs_image_check(image))
        return;
    forget_reader(&previous[EXTRA_READERS - 1]);
    memmove(previous + 1, previous, sizeof(previous) - sizeof(previous[0]));
    previous[0].reader = image;
    previous[0].partition = opened_partition;
    memcpy(previous[0].path, opened_path, strlen(opened_path) + 1);
    memcpy(previous[0].generation, generation, sizeof(generation));
    image = NULL;
}

static int open_image(struct bfpilot_ntfs_image **out, char identity[GENERATION_BYTES + 1]) {
    struct volume_setting setting;
    int rc = volume_setting(&setting);
    if (rc)
        return rc == -ENODEV ? -ENODEV : -EIO;
    struct bfpilot_ntfs_image *opened = NULL;
    rc = bfpilot_ntfs_image_open(setting.path, setting.sector, setting.partition, &opened);
    if (!rc)
        rc = bfpilot_ntfs_image_generation(opened, identity);
    if (rc) {
        bfpilot_ntfs_image_close(opened);
        return rc == -ENOENT ? -ENODEV : -EIO;
    }
    *out = opened;
    /* Only the selected handle updates selection metadata under image_lock.
     * A separate free-space reader can open outside the lock. */
    if (out == &image) {
        snprintf(opened_path, sizeof(opened_path), "%s", setting.path);
        opened_sector = setting.sector;
        opened_partition = setting.partition;
    }
    return 0;
}

/* Caller holds image_lock. True when the configured volume is still the open one. */
static int same_selection(void) {
    struct volume_setting setting;
    return !volume_setting(&setting) && !strcmp(setting.path, opened_path) &&
           setting.sector == opened_sector && setting.partition == opened_partition;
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
    if (image && same_selection() && !bfpilot_ntfs_image_check(image))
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

/* Reads may target any open drive. Never route a write or a selection
 * change through this function. A stale path cannot retarget another disk. */
static int reader_for(const char *path, int reopen, struct bfpilot_ntfs_image **out) {
    int rc = match_generation(path);
    if (rc == -ESTALE) {
        for (unsigned i = 0; i < EXTRA_READERS; i++) {
            struct previous_drive *slot = &previous[i];
            if (!slot->reader || memcmp(path + sizeof(BFPILOT_NTFS_IMAGE_ROOT),
                                        slot->generation, GENERATION_BYTES)) continue;
            if (bfpilot_ntfs_image_check(slot->reader)) {
                forget_reader(slot);
                return -ESTALE;
            }
            *out = slot->reader;
            return 0;
        }
        if (reopen) rc = select_generation(path);
    }
    if (!rc) *out = image;
    return rc;
}

int bfpilot_ntfs_visit_roots(bfpilot_ntfs_root_visit visit, void *context) {
    pthread_mutex_lock(&image_lock);
    int rc = refresh_image();
    struct bfntfs_entry entry;
    if (!rc) rc = bfpilot_ntfs_image_stat(image, BFNTFS_ROOT, &entry);
    if (!rc) rc = visit(context, generation,
                        bfpilot_ntfs_drive_path(opened_path) ? opened_path : NULL,
                        opened_partition, &entry);
    for (unsigned i = 0; !rc && i < EXTRA_READERS; i++) {
        struct previous_drive *slot = &previous[i];
        if (!slot->reader) continue;
        if (bfpilot_ntfs_image_stat(slot->reader, BFNTFS_ROOT, &entry)) {
            forget_reader(slot);
            continue;
        }
        rc = visit(context, slot->generation, slot->path, slot->partition, &entry);
    }
    pthread_mutex_unlock(&image_lock);
    return rc;
}

int bfpilot_ntfs_selected_root(const char *path) {
    pthread_mutex_lock(&image_lock);
    int selected = !match_generation(path);
    pthread_mutex_unlock(&image_lock);
    return selected;
}

int bfpilot_ntfs_lease_acquire(const char *path, struct bfpilot_ntfs_lease **out) {
    if (!out)
        return -EINVAL;
    *out = NULL;
    if (!bfpilot_ntfs_root_length(path, 0))
        return -EINVAL;
    pthread_mutex_lock(&image_lock);
    struct bfpilot_ntfs_image *reader = NULL;
    const char *key = path + sizeof(BFPILOT_NTFS_IMAGE_ROOT);
    int rc = reader_for(path, 1, &reader);
    if (!rc)
        rc = bfpilot_ntfs_image_check(reader);
    struct bfpilot_ntfs_lease *lease = NULL;
    if (!rc) {
        lease = leases;
        while (lease && memcmp(lease->generation, key, GENERATION_BYTES))
            lease = lease->next;
        if (!lease) {
            lease = calloc(1, sizeof(*lease));
            if (!lease) {
                rc = -ENOMEM;
            } else {
                rc = bfpilot_ntfs_image_read_lease(reader, &lease->fd);
                if (rc) {
                    free(lease);
                } else {
                    memcpy(lease->generation, key, GENERATION_BYTES);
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
    struct bfpilot_ntfs_image *current = NULL;
    int rc = reader_for(path, 0, &current);
    if (!rc && current != image) {
        /* Avoid a free-space walk on a non-selected drive. */
        pthread_mutex_unlock(&image_lock);
        return -EAGAIN;
    }
    if (!rc)
        rc = bfpilot_ntfs_image_check(image);
    if (!rc && !space_cached && !space_scanning && bfpilot_ntfs_drive_writable(image)) {
        /* The writer owns the disk exclusively. Never open a second reader
         * against it during a transaction. */
        rc = bfpilot_ntfs_image_info(image, 1, &cached_space);
        if (!rc) space_cached = 1;
    }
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
static int resolve_reader(struct bfpilot_ntfs_image *reader, const char *next, struct bfntfs_entry *out) {
    uint64_t id = BFNTFS_ROOT;
    while (next && *next && next[1]) {
        const char *path = next + 1;
        next = strchr(path, '/');
        size_t length = next ? (size_t)(next - path) : strlen(path);
        int rc = bfpilot_ntfs_image_lookup(reader, id, path, length, out);
        if (rc)
            return rc;
        id = out->id;
    }
    return bfpilot_ntfs_image_stat(reader, id, out);
}

static int resolve(const char *next, struct bfntfs_entry *out) {
    return resolve_reader(image, next, out);
}

int bfpilot_ntfs_resolve(const char *path, struct bfntfs_entry *entry) {
    size_t length = bfpilot_ntfs_root_length(path, 0);
    if (!length || !entry)
        return -EINVAL;
    pthread_mutex_lock(&image_lock);
    struct bfpilot_ntfs_image *reader = NULL;
    int rc = reader_for(path, 1, &reader);
    if (!rc)
        rc = resolve_reader(reader, path + length, entry);
    pthread_mutex_unlock(&image_lock);
    return rc;
}

int bfpilot_ntfs_drive_editing(void) {
    pthread_mutex_lock(&image_lock);
    int enabled = bfpilot_ntfs_drive_writable(image);
    pthread_mutex_unlock(&image_lock);
    return enabled;
}

int bfpilot_ntfs_folder_creation_enabled(void) {
    struct volume_setting setting;
    if (volume_setting(&setting)) return 0;
    if (bfpilot_ntfs_drive_path(setting.path)) return bfpilot_ntfs_drive_editing();
    return setting.writable;
}

int bfpilot_ntfs_selected_volume(char path[1024], int *writable) {
    struct volume_setting setting;
    int rc = volume_setting(&setting);
    if (!rc) {
        memcpy(path, setting.path, sizeof(setting.path));
        *writable = bfpilot_ntfs_drive_path(setting.path) ? bfpilot_ntfs_drive_editing() : setting.writable;
    }
    return rc;
}

#define PARTITIONS_TRIED 32u

/* These only say that this slot holds no readable NTFS volume. */
static int no_volume_here(int rc) {
    return rc == -EINVAL || rc == -ENOTSUP || rc == -ENOENT || rc == -EBADMSG;
}

#ifdef __linux__
#define DISK_PREFIX "/dev/loop"
#else
#define DISK_PREFIX "/dev/da"
#endif

/* Inexpensive change hint for the open Files page. Do not open disks or read
 * partitions on the periodic places request. A click always validates again. */
uint64_t bfpilot_ntfs_device_hint(void) {
    uint64_t hint = 0;
    for (unsigned n = 0; n < 16; ++n) {
        char name[32];
        struct stat st;
        snprintf(name, sizeof(name), DISK_PREFIX "%u", n);
        if (!lstat(name, &st) && (S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode))) {
            hint = hint * 16777619u + n + 1;
            hint = hint * 16777619u + st.st_ino;
            hint = hint * 16777619u + st.st_ctime;
        }
    }
    return hint;
}

static int scan_node(struct bfpilot_ntfs_drive *drive, unsigned last,
                     int (*found)(const struct bfpilot_ntfs_drive *, void *), void *context,
                     unsigned *count, int *failed) {
    struct bfpilot_ntfs_image *probe = NULL;
    unsigned sector = 0;
    int rc = bfpilot_ntfs_drive_open(drive->path, &sector, &probe);
    if (rc) {
        if (rc != -ENXIO && rc != -ENOENT) {
            bfpilot_log("ntfs: %s open/geometry rc=%d", drive->path, rc);
            *failed = 1;
        }
        return 0;
    }
    int result = 0, first = 0, second = 0;
    for (unsigned slot = 0; slot <= last; slot++) {
        struct bfntfs_info info;
        rc = bfpilot_ntfs_probe_slot(probe, sector, slot, &info);
        if (!slot) first = rc;
        if (slot == 1) second = rc;
        if (!rc) {
            result = bfpilot_ntfs_image_generation(probe, drive->generation);
            if (result) { *failed = 1; result = 0; break; }
            drive->partition = slot;
            drive->bytes = info.volume_bytes;
            result = found(drive, context);
            ++*count;
            if (result || !slot) break;
        } else if (!no_volume_here(rc)) {
            *failed = 1;
            break;
        }
    }
    bfpilot_log("ntfs: %s sector=%u bare=%d first=%d last=%d volumes=%u",
                drive->path, sector, first, second, rc, *count);
    bfpilot_ntfs_image_close(probe);
    return result;
}

int bfpilot_ntfs_find_drives(int (*found)(const struct bfpilot_ntfs_drive *, void *), void *context) {
    int failures = 0;
    for (unsigned number = 0; number < 16; ++number) {
        struct bfpilot_ntfs_drive drive = {0};
        snprintf(drive.path, sizeof(drive.path), DISK_PREFIX "%u", number);
        struct stat st;
        if (lstat(drive.path, &st)) {
            if (errno != ENOENT) ++failures;
            continue;
        }
        unsigned count = 0;
        int failed = 0;
        int rc = scan_node(&drive, PARTITIONS_TRIED, found, context, &count, &failed);
        if (rc) return rc;
        /* Some enclosures expose an OS partition whose enclosing disk
         * geometry differs from the original GPT. Only probe an actual
         * device node, and never fall back after an I/O error. */
        if (!failed && !count) {
            for (unsigned part = 1; part <= PARTITIONS_TRIED && !failed; ++part) {
                snprintf(drive.path, sizeof(drive.path), DISK_PREFIX "%up%u", number, part);
                if (lstat(drive.path, &st)) {
                    if (errno != ENOENT) failed = 1;
                    continue;
                }
                if (!S_ISCHR(st.st_mode) && !S_ISBLK(st.st_mode)) continue;
                rc = scan_node(&drive, 0, found, context, &count, &failed);
                if (rc) return rc;
            }
        }
        failures += failed;
    }
    return failures;
}

static int select_volume(const char *path, int writable, int wanted, unsigned *partition_out, char *opened_id);

int bfpilot_ntfs_select_volume(const char *path, int writable, unsigned *partition_out) {
    return select_volume(path, writable, -1, partition_out, NULL);
}

int bfpilot_ntfs_select_drive(const char *path, unsigned partition, char *opened_id) {
    if (!path || !bfpilot_ntfs_drive_path(path) || partition > PARTITIONS_TRIED)
        return -EINVAL;
    return select_volume(path, 0, (int)partition, NULL, opened_id);
}

/* Check the candidate is an NTFS volume (bare, or the first NTFS partition),
 * then save the selection atomically. A null path clears it. */
static int select_volume(const char *path, int writable, int wanted, unsigned *partition_out, char *opened_id) {
    const char *location = getenv("BFPILOT_NTFS_IMAGE_PATH");
    if (location && *location)
        return -EPERM; /* the environment pins the volume */
    pthread_mutex_lock(&image_lock);
    int rc = leases ? -EBUSY : space_scanning ? -EAGAIN : 0;
    struct bfpilot_ntfs_image *chosen = NULL;
    char id[GENERATION_BYTES + 1];
    unsigned partition = 0, sector = 512;
    if (!rc && path) {
        if (path[0] != '/' || strlen(path) >= 1024 || strchr(path, '\n') || bfpilot_ntfs_path(path))
            rc = -EINVAL;
        struct stat kind;
        if (!rc && lstat(path, &kind))
            rc = -errno;
        else if (!rc && bfpilot_ntfs_drive_path(path) && !S_ISBLK(kind.st_mode) && !S_ISCHR(kind.st_mode))
            rc = -ENOTSUP;
        else if (!rc && !S_ISREG(kind.st_mode) && !bfpilot_ntfs_drive_path(path))
            rc = -ENOTSUP;
        else if (!rc && !S_ISREG(kind.st_mode) && writable)
            rc = -EROFS;
        int opened = -EINVAL;
        unsigned first = wanted < 0 ? 0 : (unsigned)wanted;
        unsigned last = wanted < 0 ? PARTITIONS_TRIED : (unsigned)wanted;
        /* A drive reports its own sector size, an image does not. */
        for (sector = 512; !rc && opened; sector = 4096) {
            for (partition = first; opened && no_volume_here(opened) && partition <= last; partition++) {
                struct bfpilot_ntfs_image *probe = NULL;
                opened = bfpilot_ntfs_image_open(path, sector, partition, &probe);
                if (!opened && opened_id) {
                    rc = bfpilot_ntfs_image_generation(probe, id);
                    if (!rc) {
                        chosen = probe;
                        probe = NULL;
                    }
                }
                bfpilot_ntfs_image_close(probe);
                if (!opened)
                    break;
            }
            if (!opened)
                break;
            if (!no_volume_here(opened))
                rc = opened;
            else if (sector == 4096 || bfpilot_ntfs_drive_path(path))
                rc = -EINVAL; /* no NTFS volume found */
        }
    }
    const char *file = selection_file();
    if (!rc && !path) {
        if (unlink(file) && errno != ENOENT)
            rc = -errno;
    } else if (!rc) {
        char temporary[1100];
        int len = snprintf(temporary, sizeof(temporary), "%s.tmp.XXXXXX", file);
        int fd = len > 0 && (size_t)len < sizeof(temporary) ? mkstemp(temporary) : -1;
        if (fd < 0) {
            rc = len <= 0 || (size_t)len >= sizeof(temporary) ? -ENAMETOOLONG : -errno;
        } else {
            char text[1200];
            int length = snprintf(text, sizeof(text), "BFNTFS1\n%s\n%u %u %d\n",
                                  path, sector, partition, writable ? 1 : 0);
            ssize_t written = write(fd, text, (size_t)length);
            if (written != length)
                rc = written < 0 ? -errno : -EIO;
            else if (fsync(fd))
                rc = -errno;
            if (close(fd) && !rc)
                rc = -errno;
            if (!rc && rename(temporary, file))
                rc = -errno;
            if (rc)
                unlink(temporary);
        }
    }
    if (!rc) {
        switch_reader(path, partition);
        bfpilot_ntfs_image_close(image);
        image = chosen;
        if (chosen) {
            memcpy(opened_id, id, sizeof(id));
            memcpy(generation, id, sizeof(id));
            memcpy(opened_path, path, strlen(path) + 1);
            opened_sector = sector;
            opened_partition = partition;
        }
        space_cached = 0;
        if (partition_out)
            *partition_out = partition;
    } else bfpilot_ntfs_image_close(chosen);
    pthread_mutex_unlock(&image_lock);
    return rc;
}

/* Do not share a raw writer with another known NTFS implementation. */
static int drive_in_use(void) {
    if (leases || space_scanning) return 1;
#if defined(BFPILOT_WEB_PORT) && !defined(__linux__)
    bfpilot_proc_t *list = calloc(1024, sizeof(*list));
    if (!list) return 1;
    int count = bfpilot_platform_processes(list, 1024);
    int busy = count <= 0 || count >= 1024;
    for (int i = 0; i < count && !busy; ++i)
        busy = !strncmp(list[i].name, "web-file-mgr", 12);
    free(list);
    return busy;
#else
    return 0;
#endif
}

static int check_package_sources(const void *root) {
    if (bfpilot_ntfs_drive_writable(image) && (drive_in_use() || !same_selection()))
        return -EBUSY;
    return bfps_journal_check_image(BFPILOT_PKG_SOURCE_DIRECTORY, root,
                                    sizeof(BFPILOT_NTFS_IMAGE_ROOT) + GENERATION_BYTES);
}

/* Only the exact root the owner just opened can be upgraded. The selection
 * on disk remains read-only across restarts and device replacement. */
int bfpilot_ntfs_enable_writes(const char *root) {
    if (!root || !*root || bfpilot_ntfs_root_length(root, 0) != strlen(root)) return -EINVAL;
    pthread_mutex_lock(&image_lock);
    int rc = match_generation(root);
    if (!rc && (!same_selection() || !bfpilot_ntfs_drive_path(opened_path))) rc = -ESTALE;
    if (!rc && drive_in_use()) rc = -EBUSY;
    if (!rc && (rc = check_package_sources(root)) == -EBUSY) rc = -ETXTBSY;
    if (!rc) {
        forget_all();
        uint32_t stage = 0;
        rc = bfpilot_ntfs_drive_enable(image, opened_partition, &stage);
        if (rc) bfpilot_log("ntfs: drive preflight stage=%u rc=%d", stage, rc);
    }
    if (!rc) {
        space_cached = 0;
        rc = bfpilot_ntfs_image_generation(image, generation);
    }
    pthread_mutex_unlock(&image_lock);
    return rc;
}

static void publish_drive_change(const char *next) {
    if (next[0] && bfpilot_ntfs_drive_writable(image)) {
        memcpy(generation, next, sizeof(generation));
        space_cached = 0;
    }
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

static int ntfs_now(uint64_t *out) {
    time_t now = time(NULL);
    const uint64_t epoch = UINT64_C(11644473600);
    const uint64_t units = UINT64_C(10000000);
    if (now < 0 || (uint64_t)now > UINT64_MAX / units - epoch)
        return -EIO;
    *out = ((uint64_t)now + epoch) * units;
    return 0;
}

/* Split a generation-qualified member path into its parent path and name. */
static int split_member(const char *path, size_t *root, char parent[1024], const char **name) {
    *root = bfpilot_ntfs_root_length(path, 1);
    if (!*root)
        return -EINVAL;
    const char *slash = strrchr(path, '/');
    size_t length = (size_t)(slash - path);
    if (length >= 1024)
        return -ENAMETOOLONG;
    memcpy(parent, path, length);
    parent[length] = 0;
    *name = slash + 1;
    return **name ? 0 : -EINVAL;
}

/* Caller holds image_lock. Resolve a folder below the volume root. */
static int resolve_directory(const char *suffix, struct bfntfs_entry *entry) {
    int rc = resolve(suffix, entry);
    if (!rc && entry->kind != BFNTFS_DIRECTORY)
        rc = -ENOTDIR;
    return rc;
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

    uint64_t timestamp;
    if (ntfs_now(&timestamp))
        return -EIO;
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
        publish_drive_change(next_generation);
        detail->stage = bfpilot_ntfs_image_mkdir_stage();
    }
    describe_mkdir(detail);
    pthread_mutex_unlock(&image_lock);
    return rc;
}

int bfpilot_ntfs_upload(const char *path, const struct bfpilot_ntfs_file_source *source,
                        char next_generation[GENERATION_BYTES + 1], const char **stage) {
    static unsigned counter;
    next_generation[0] = 0;
    *stage = "request";
    if (!bfpilot_ntfs_folder_creation_enabled())
        return -EROFS;
    size_t root;
    char parent[1024];
    const char *name;
    uint64_t timestamp;
    int rc = split_member(path, &root, parent, &name);
    if (rc)
        return rc;
    if (ntfs_now(&timestamp))
        return -EIO;
    pthread_mutex_lock(&image_lock);
    struct bfntfs_entry dir, existing;
    uint64_t victim = 0, victim_bytes = 0, created = 0;
    rc = select_generation(path);
    if (!rc)
        rc = resolve_directory(parent + root, &dir);
    if (!rc) {
        rc = bfpilot_ntfs_image_lookup(image, dir.id, name, strlen(name), &existing);
        if (!rc && existing.kind != BFNTFS_FILE)
            rc = -EISDIR;
        else if (!rc && source->keep_existing)
            rc = -EEXIST;
        else if (!rc) {
            victim = existing.id;
            victim_bytes = existing.size;
        } else if (rc == -ENOENT)
            rc = 0;
    }
    *stage = rc ? "resolve-target" : "";
    /* Refuse before receiving a body that cannot fit. Uses the free space
     * already measured for this exact image (the cache is cleared on every
     * change); otherwise the writer's own allocation check decides. */
    if (!rc && space_cached && source->total > cached_space.free_bytes &&
        source->total - cached_space.free_bytes > victim_bytes) {
        rc = -ENOSPC;
        *stage = "space";
    }
    if (!rc) {
        char staged[64];
        snprintf(staged, sizeof(staged), ".bfpilot-upload-%08lx%04x.part",
                 (unsigned long)time(NULL), ++counter & 0xffffu);
        rc = bfpilot_ntfs_image_create_file(image, dir.id, staged, strlen(staged), name, strlen(name),
                                           timestamp, source, victim, check_package_sources, parent,
                                           &created, next_generation);
        publish_drive_change(next_generation);
        *stage = bfpilot_ntfs_image_mkdir_stage();
    }
    pthread_mutex_unlock(&image_lock);
    return rc;
}

struct first_child {
    char name[766];
    size_t length;
};

static int take_first(void *context, const char *name, size_t length, const struct bfntfs_entry *entry) {
    (void)entry;
    struct first_child *child = context;
    if (length >= sizeof(child->name))
        return 1;
    memcpy(child->name, name, length);
    child->name[length] = 0;
    child->length = length;
    return 1;
}

/* Caller holds image_lock. Returns 1 with the first child name, 0 when the
 * folder is empty, or a negative errno. */
static int first_child(uint64_t id, struct first_child *child) {
    child->length = 0;
    int rc = bfpilot_ntfs_image_list(image, id, take_first, child);
    if (child->length)
        return 1;
    return rc == -ECANCELED ? -ENAMETOOLONG : rc;
}

int bfpilot_ntfs_remove(const char *path, int recursive, char next_generation[GENERATION_BYTES + 1],
                        const char **stage) {
    next_generation[0] = 0;
    *stage = "request";
    if (!bfpilot_ntfs_folder_creation_enabled())
        return -EROFS;
    size_t root, base = strlen(path);
    char parent[1024], current[1024];
    const char *name;
    int rc = split_member(path, &root, parent, &name);
    if (rc)
        return rc;
    if (base >= sizeof(current))
        return -ENAMETOOLONG;
    memcpy(current, path, base + 1);
    char last[GENERATION_BYTES + 1] = "";
    pthread_mutex_lock(&image_lock);
    rc = select_generation(path);
    /* Depth-first: descend to a file or empty folder, remove it, then return
     * to its parent. Every step re-resolves by path on the refreshed image. */
    while (!rc) {
        struct bfntfs_entry entry, dir;
        struct first_child child;
        *stage = "resolve-target";
        rc = resolve(current + root, &entry);
        if (rc)
            break;
        if (entry.kind == BFNTFS_DIRECTORY) {
            rc = first_child(entry.id, &child);
            if (rc < 0)
                break;
            if (rc == 1) {
                if (!recursive) {
                    rc = -ENOTEMPTY;
                    break;
                }
                size_t used = strlen(current);
                if (used + 1 + child.length >= sizeof(current)) {
                    rc = -ENAMETOOLONG;
                    break;
                }
                current[used] = '/';
                memcpy(current + used + 1, child.name, child.length + 1);
                rc = 0;
                continue;
            }
        } else if (entry.kind != BFNTFS_FILE) {
            rc = -ENOTSUP;
            break;
        }
        int target = strlen(current) == base;
        char *slash = strrchr(current, '/');
        *slash = 0;
        rc = resolve_directory(current + root, &dir);
        if (!rc) {
            /* Guard against package records for the generation now open. */
            memcpy(parent + sizeof(BFPILOT_NTFS_IMAGE_ROOT), generation, GENERATION_BYTES);
            rc = bfpilot_ntfs_image_remove(image, dir.id, slash + 1, strlen(slash + 1), entry.id,
                                          check_package_sources, parent, next_generation);
            publish_drive_change(next_generation);
            *stage = bfpilot_ntfs_image_mkdir_stage();
        }
        if (next_generation[0])
            memcpy(last, next_generation, sizeof(last));
        if (rc || target)
            break;
        /* The write replaced the image identity; reopen before continuing
         * with the parent folder. */
        rc = refresh_image();
    }
    /* Earlier steps changed the image even when a later one was refused. */
    if (!next_generation[0] && last[0])
        memcpy(next_generation, last, sizeof(last));
    pthread_mutex_unlock(&image_lock);
    return rc;
}

int bfpilot_ntfs_rename(const char *path, const char *target, char next_generation[GENERATION_BYTES + 1],
                        const char **stage) {
    next_generation[0] = 0;
    *stage = "request";
    if (!bfpilot_ntfs_folder_creation_enabled())
        return -EROFS;
    size_t root, target_root;
    char parent[1024], target_parent[1024];
    const char *name, *target_name;
    int rc = split_member(path, &root, parent, &name);
    if (!rc)
        rc = split_member(target, &target_root, target_parent, &target_name);
    if (rc)
        return rc;
    size_t length = strlen(path);
    if (root != target_root || memcmp(path, target, root) ||
        (!strncmp(target, path, length) && (target[length] == '/' || !target[length])))
        return -EINVAL;
    pthread_mutex_lock(&image_lock);
    struct bfntfs_entry entry, from, to;
    rc = select_generation(path);
    *stage = "resolve-target";
    if (!rc)
        rc = resolve(path + root, &entry);
    if (!rc)
        rc = resolve_directory(parent + root, &from);
    if (!rc)
        rc = resolve_directory(target_parent + root, &to);
    if (!rc) {
        rc = bfpilot_ntfs_image_rename(image, from.id, entry.id, name, strlen(name), to.id,
                                      target_name, strlen(target_name), check_package_sources,
                                      parent, next_generation);
        publish_drive_change(next_generation);
        *stage = bfpilot_ntfs_image_mkdir_stage();
    }
    pthread_mutex_unlock(&image_lock);
    return rc;
}

int bfpilot_ntfs_stat_entry(const char *path, uint64_t id, struct bfntfs_entry *entry) {
    struct bfpilot_ntfs_image *reader = NULL;
    pthread_mutex_lock(&image_lock);
    int rc = reader_for(path, 0, &reader);
    if (!rc)
        rc = bfpilot_ntfs_image_stat(reader, id, entry);
    pthread_mutex_unlock(&image_lock);
    return rc;
}

int bfpilot_ntfs_list_entries(const char *path, uint64_t id, bfntfs_visit visit, void *context) {
    struct bfpilot_ntfs_image *reader = NULL;
    pthread_mutex_lock(&image_lock);
    int rc = reader_for(path, 0, &reader);
    if (!rc)
        rc = bfpilot_ntfs_image_list(reader, id, visit, context);
    pthread_mutex_unlock(&image_lock);
    return rc;
}

ssize_t bfpilot_ntfs_read_entry(const char *path, uint64_t id, uint64_t offset, void *buf, size_t size) {
    size_t want = size < BFNTFS_MAX_READ ? size : BFNTFS_MAX_READ;
    struct bfpilot_ntfs_image *reader = NULL;
    pthread_mutex_lock(&image_lock);
    ssize_t got = reader_for(path, 0, &reader);
    if (!got)
        got = bfpilot_ntfs_image_pread(reader, id, offset, buf, want);
    pthread_mutex_unlock(&image_lock);
    return got;
}
