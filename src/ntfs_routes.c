#include "ntfs_routes.h"
#include "mime.h"
#include "ntfs_image.h"
#include "path_ops.h"
#include "url_codec.h"
#include "web_range.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROUTE_LIMIT 4u
#define LIST_LIMIT (16u * 1024u * 1024u)
#define STREAM_CHUNK (512u * 1024u)
#define GENERATION_BYTES 32

static pthread_once_t mount_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t image_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint active_requests;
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
    uint64_t nonce[2];
    arc4random_buf(nonce, sizeof(nonce));
    snprintf(generation, sizeof(generation), "%016" PRIx64 "%016" PRIx64, nonce[0], nonce[1]);
}

static const char *after_root(const char *path) {
    return bfpilot_ntfs_path(path) ? path + sizeof(BFPILOT_NTFS_IMAGE_ROOT) - 1 : NULL;
}

int bfpilot_ntfs_file_url(const char *path) {
    return !strncmp(path, "/fs/", 4) && after_root(path + 3);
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
        if (*part++ != '/' || !*part)
            return 0;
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

static int is_head(const http_request_t *req) {
    return !strcmp(req->method, "HEAD");
}

static int route_error(const http_request_t *req, int status, const char *message) {
    if (is_head(req))
        return websrv_send_headers(req->fd, status, "application/json", 0, NULL);
    return websrv_send_error_json(req->fd, status, message);
}

static int image_error(const http_request_t *req, int error) {
    switch (error) {
    case -ESTALE: return route_error(req, 409, "NTFS image generation is stale");
    case -ENOENT:
    case -ENOTDIR: return route_error(req, 404, "NTFS entry not found");
    case -ENODEV: return route_error(req, 404, "No NTFS image configured");
    case -EINVAL: return route_error(req, 400, "Invalid NTFS image path");
    case -ENOTSUP:
    case -EISDIR: return route_error(req, 409, "Unsupported NTFS entry");
    case -EFBIG: return route_error(req, 413, "NTFS listing exceeds the response size limit");
    default: return route_error(req, 503, "NTFS image is unavailable");
    }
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
    pthread_once(&mount_once, init_image);
    if (mount_error)
        return mount_error;
    pthread_mutex_lock(&image_lock);
    int rc = resolve(after_root(path), entry);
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

struct listing {
    char *data;
    size_t length;
    size_t capacity;
    unsigned entries;
    int error;
    const char *display_name;
};

static void append(struct listing *list, const char *data, size_t length) {
    if (list->error)
        return;
    if (length > LIST_LIMIT - list->length) {
        list->error = -EFBIG;
        return;
    }
    if (length > list->capacity - list->length) {
        size_t capacity = list->capacity ? list->capacity : 4096;
        while (capacity < list->length + length)
            capacity *= 2;
        char *buffer = realloc(list->data, capacity);
        if (!buffer) {
            list->error = -ENOMEM;
            return;
        }
        list->data = buffer;
        list->capacity = capacity;
    }
    memcpy(list->data + list->length, data, length);
    list->length += length;
}

static void text(struct listing *list, const char *value) {
    append(list, value, strlen(value));
}

static void quoted(struct listing *list, const char *value, size_t length) {
    text(list, "\"");
    const char *start = value;
    for (const char *p = value; p < value + length && !list->error; ++p) {
        if (*p == '"' || *p == '\\') {
            append(list, start, (size_t)(p - start));
            text(list, "\\");
            start = p;
        }
    }
    append(list, start, (size_t)(value + length - start));
    text(list, "\"");
}

static int add_entry(void *context, const char *name, size_t length,
                     const struct bfntfs_entry *entry) {
    struct listing *list = context;
    if (list->entries++)
        text(list, ",");
    text(list, "{\"name\":");
    quoted(list, name, length);
    if (list->display_name) {
        text(list, ",\"displayName\":");
        quoted(list, list->display_name, strlen(list->display_name));
        text(list, ",\"virtual\":true");
    }
    char metadata[180];
    snprintf(metadata, sizeof(metadata),
             ",\"dir\":%s,\"link\":%s,\"mode\":%u,\"size\":%" PRIu64 ",\"mtime\":%" PRId64 "}",
             entry->kind == BFNTFS_DIRECTORY ? "true" : "false",
             entry->kind == BFNTFS_REPARSE ? "true" : "false",
             entry->kind == BFNTFS_DIRECTORY ? 0555u : 0444u, entry->size, entry->modified);
    text(list, metadata);
    return list->error != 0;
}

static int send_json(const http_request_t *req, const char *data, size_t length) {
    if (is_head(req))
        return websrv_send_headers(req->fd, 200, "application/json", length, NULL);
    return websrv_send(req->fd, 200, "application/json", data, length);
}

static int listing_request(const http_request_t *req, const char *path, const char *suffix) {
    struct listing list = {0};
    text(&list, "{\"ok\":true,\"readOnly\":true,\"protocol\":\"ntfs\",\"path\":");
    quoted(&list, path, strlen(path));
    text(&list, ",\"entries\":[");
    struct bfntfs_entry target;
    pthread_mutex_lock(&image_lock);
    int rc;
    if (!*suffix || !strcmp(suffix, "/")) {
        rc = bfpilot_ntfs_image_stat(image, BFNTFS_ROOT, &target);
        if (!rc) {
            list.display_name = "NTFS image";
            (void)add_entry(&list, generation, GENERATION_BYTES, &target);
        }
    } else {
        rc = resolve(suffix, &target);
        if (!rc)
            rc = bfpilot_ntfs_image_list(image, target.id, add_entry, &list);
    }
    pthread_mutex_unlock(&image_lock);
    text(&list, "]}");
    if (list.error && (!rc || rc == -ECANCELED))
        rc = list.error;
    int sent = rc ? image_error(req, rc) : send_json(req, list.data, list.length);
    free(list.data);
    return sent;
}

static int stat_request(const http_request_t *req, const char *path, const char *suffix) {
    struct bfntfs_entry entry;
    pthread_mutex_lock(&image_lock);
    int rc = resolve(suffix, &entry);
    pthread_mutex_unlock(&image_lock);
    if (rc)
        return image_error(req, rc);
    struct listing stat = {0};
    text(&stat, "{\"ok\":true,\"readOnly\":true,\"protocol\":\"ntfs\",\"path\":");
    quoted(&stat, path, strlen(path));
    char metadata[180];
    snprintf(metadata, sizeof(metadata),
             ",\"dir\":%s,\"mode\":%u,\"size\":%" PRIu64 ",\"mtime\":%" PRId64
             ",\"statvfs\":false}",
             entry.kind == BFNTFS_DIRECTORY ? "true" : "false",
             entry.kind == BFNTFS_DIRECTORY ? 0555u : 0444u, entry.size, entry.modified);
    text(&stat, metadata);
    int sent = stat.error ? image_error(req, stat.error) : send_json(req, stat.data, stat.length);
    free(stat.data);
    return sent;
}

static ssize_t read_chunk(uint64_t id, char *buf, size_t offset, size_t left) {
    size_t want = left < STREAM_CHUNK ? left : STREAM_CHUNK;
    ssize_t got = bfpilot_ntfs_read_entry(id, offset, buf, want);
    return got >= 0 && (size_t)got != want ? -EIO : got;
}

static int file_request(const http_request_t *req, const char *path, const char *suffix) {
    struct bfntfs_entry entry;
    pthread_mutex_lock(&image_lock);
    int rc = resolve(suffix, &entry);
    pthread_mutex_unlock(&image_lock);
    if (rc)
        return image_error(req, rc);
    if (entry.kind != BFNTFS_FILE || entry.size > SIZE_MAX)
        return image_error(req, -ENOTSUP);

    size_t offset, left;
    char range[BFPILOT_RANGE_HEADERS_SIZE];
    int status = web_file_range(req->range, (size_t)entry.size, &offset, &left, range);
    char headers[BFPILOT_RANGE_HEADERS_SIZE + 80];
    snprintf(headers, sizeof(headers),
             "%sContent-Security-Policy: default-src 'none'; sandbox\r\n", range);
    const char *mime = mime_get_type(path);
    if (!mime)
        mime = "application/octet-stream";
    if (!left || is_head(req))
        return websrv_send_headers(req->fd, status, mime, left, headers);

    char *buffer = malloc(left < STREAM_CHUNK ? left : STREAM_CHUNK);
    if (!buffer)
        return image_error(req, -ENOMEM);
    ssize_t got = read_chunk(entry.id, buffer, offset, left);
    if (got < 0) {
        free(buffer);
        return image_error(req, (int)got);
    }
    rc = websrv_send_headers(req->fd, status, mime, left, headers);
    while (!rc) {
        if (got < 0 || websrv_write_all(req->fd, buffer, (size_t)got)) {
            rc = -1;
            break;
        }
        offset += (size_t)got;
        left -= (size_t)got;
        if (!left)
            break;
        got = read_chunk(entry.id, buffer, offset, left);
    }
    free(buffer);
    return rc;
}

int bfpilot_ntfs_route(const http_request_t *req, int *result) {
    char query_path[sizeof(req->path)];
    int file = bfpilot_ntfs_file_url(req->path);
    int list = !strcmp(req->path, "/api/fs/list");
    int stat = !strcmp(req->path, "/api/fs/stat");
    const char *path = file ? req->path + 3 : query_path;
    if (!file && ((!list && !stat) ||
        !bfpilot_form_arg_raw(req->query, "path", query_path, sizeof(query_path))))
        return 0;
    const char *suffix = after_root(path);
    if (!suffix)
        return 0;
    if (strcmp(req->method, "GET") && !is_head(req)) {
        *result = route_error(req, 405, "NTFS image is read-only");
        return 1;
    }
    unsigned active = atomic_fetch_add(&active_requests, 1);
    if (active >= ROUTE_LIMIT) {
        atomic_fetch_sub(&active_requests, 1);
        *result = route_error(req, 503, "NTFS image reader is busy");
        return 1;
    }
    pthread_once(&mount_once, init_image);
    if (mount_error)
        *result = image_error(req, mount_error == -ENODEV ? -ENODEV : -EIO);
    else if (file)
        *result = file_request(req, path, suffix);
    else if (list)
        *result = listing_request(req, path, suffix);
    else
        *result = stat_request(req, path, suffix);
    atomic_fetch_sub(&active_requests, 1);
    return 1;
}
