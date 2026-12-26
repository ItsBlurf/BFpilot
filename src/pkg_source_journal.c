#include "pkg_source_journal.h"
#include "fs_at.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int bfps_journal_filename(const char *name) {
    return strlen(name) == 36 && !strcmp(name + 32, ".src") && bfps_token_valid(name, 32);
}

static int read_record(int directory, const char *name, mode_t refused, char token[33],
                       uint64_t *seen, char *path, size_t capacity,
                       bfpilot_pkg_source_stamp_t *stamp) {
    int fd = bfpilot_fs_openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK, 0);
    if (fd < 0)
        return -errno;
    struct stat st;
    unsigned char data[BFPS_SOURCE_JOURNAL_MAX];
    int rc = fstat(fd, &st) ? -errno : 0;
    if (!rc && (!S_ISREG(st.st_mode) || (st.st_mode & refused) || st.st_size < 0 ||
                (uint64_t)st.st_size > sizeof(data) || (st.st_uid != geteuid() && st.st_uid != 0)))
        rc = -EBADMSG;
    size_t used = 0;
    while (!rc && used < (size_t)st.st_size) {
        ssize_t n = read(fd, data + used, (size_t)st.st_size - used);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            rc = n < 0 ? -errno : -EBADMSG;
        else
            used += (size_t)n;
    }
    if (close(fd) && !rc)
        rc = -errno;
    if (!rc && (bfps_journal_decode(data, used, token, seen, path, capacity, stamp) ||
                memcmp(token, name, 32)))
        rc = -EBADMSG;
    return rc;
}

int bfps_journal_read_at(int directory, const char *name, char token[33],
                         uint64_t *seen, char *path, size_t capacity,
                         bfpilot_pkg_source_stamp_t *stamp) {
    return read_record(directory, name, 077, token, seen, path, capacity, stamp);
}

/* This only looks for a reason to refuse a write. Records opened by a recursive
 * permission change still count, and must not block every NTFS drive. */
int bfps_journal_check_image(const char *path, const char *root, size_t length) {
    if (!path || !root || !length || length >= BFPILOT_PKG_SOURCE_PATH_SIZE)
        return -EINVAL;
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return errno == ENOENT ? 0 : -errno;
    struct stat st;
    int rc = fstat(fd, &st) ? -errno : 0;
    if (!rc && (!S_ISDIR(st.st_mode) || (st.st_uid != geteuid() && st.st_uid != 0)))
        rc = -EACCES;
    DIR *directory = rc ? NULL : fdopendir(fd);
    if (!directory) {
        if (!rc) rc = -errno;
        close(fd);
        return rc;
    }
    time_t now = time(NULL);
    unsigned scanned = 0;
    for (;;) {
        errno = 0;
        struct dirent *item = readdir(directory);
        if (!item) {
            rc = -errno;
            break;
        }
        if (++scanned > BFPS_SOURCE_SCAN_MAX) {
            rc = -E2BIG;
            break;
        }
        if (!bfps_journal_filename(item->d_name))
            continue;
        char token[33], source[BFPILOT_PKG_SOURCE_PATH_SIZE];
        uint64_t seen;
        bfpilot_pkg_source_stamp_t stamp;
        rc = read_record(fd, item->d_name, 0, token, &seen, source, sizeof(source), &stamp);
        if (rc == -ENOENT)
            continue;
        if (rc)
            break;
        if (now >= 0 && (uint64_t)now >= seen && (uint64_t)now - seen > BFPS_SOURCE_IDLE_SECONDS)
            continue;
        if (!strncmp(source, root, length) && source[length] == '/') {
            rc = -EBUSY;
            break;
        }
    }
    if (closedir(directory) && !rc)
        rc = -errno;
    return rc;
}
