#include "ntfs_routes.h"
#include "diag.h"
#include "mime.h"
#include "ntfs_mount.h"
#include "path_ops.h"
#include "url_codec.h"
#include "web_range.h"

#include <errno.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROUTE_LIMIT 4u
#define LIST_LIMIT (16u * 1024u * 1024u)
#define STREAM_CHUNK (512u * 1024u)
static atomic_uint active_requests;

static const char *after_root(const char *path) {
    return bfpilot_ntfs_path(path) ? path + sizeof(BFPILOT_NTFS_IMAGE_ROOT) - 1 : NULL;
}

int bfpilot_ntfs_file_url(const char *path) {
    return !strncmp(path, "/fs/", 4) && after_root(path + 3);
}

static int is_head(const http_request_t *req) {
    return !strcmp(req->method, "HEAD");
}

static int route_error(const http_request_t *req, int status, const char *message) {
    if (is_head(req))
        return websrv_send_headers(req->fd, status, "application/json", 0, NULL);
    return websrv_send_error_json(req->fd, status, message);
}

/* One table for NTFS failures: HTTP status and user message. */
static int error_status(int error, const char **message) {
    switch (error) {
    case -ESTALE: *message = "NTFS image generation is stale"; return 409;
    case -ENOENT:
    case -ENOTDIR: *message = "NTFS entry not found"; return 404;
    case -ENODEV: *message = "No NTFS image configured"; return 404;
    case -EINVAL:
    case -ENAMETOOLONG: *message = "Invalid NTFS image path"; return 400;
    case -EROFS: *message = "NTFS image writes are disabled"; return 403;
    case -EACCES: *message = "NTFS image or folder permissions denied this operation"; return 403;
    case -ENOSPC: *message = "NTFS image has insufficient space"; return 507;
    case -EBUSY: *message = "NTFS image is busy"; return 503;
    case -ENOTSUP:
    case -EISDIR: *message = "Unsupported NTFS entry"; return 409;
    case -EFBIG: *message = "NTFS listing exceeds the response size limit"; return 413;
    default: *message = "NTFS image is unavailable"; return 503;
    }
}

static int image_error(const http_request_t *req, int error) {
    const char *message;
    int status = error_status(error, &message);
    return route_error(req, status, message);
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

static int add_root(void *context, const char *id, const char *drive, unsigned partition,
                    const struct bfntfs_entry *entry) {
    struct listing *list = context;
    char label[96];
    if (drive) snprintf(label, sizeof(label), "NTFS %s [%u]", drive, partition);
    list->display_name = drive ? label : "NTFS image";
    int rc = add_entry(context, id, strlen(id), entry);
    list->display_name = NULL;
    return rc;
}

static int listing_request(const http_request_t *req, const char *path, const char *suffix) {
    struct listing list = {0};
    text(&list, "{\"ok\":true,\"readOnly\":true,\"protocol\":\"ntfs\",");
    if (*suffix && strcmp(suffix, "/") && bfpilot_ntfs_folder_creation_enabled())
        text(&list, "\"canMkdir\":true,\"canUpload\":true,\"canRename\":true,"
                    "\"canDeleteFile\":true,\"canDeleteFolder\":true,"
                    "\"canCreateText\":true,\"canEditText\":true,\"canCopyFolder\":true,");
    text(&list, "\"path\":");
    quoted(&list, path, strlen(path));
    text(&list, ",\"entries\":[");
    struct bfntfs_entry target;
    int rc;
    if (!*suffix || !strcmp(suffix, "/")) {
        rc = bfpilot_ntfs_visit_roots(add_root, &list);
    } else {
        rc = bfpilot_ntfs_resolve(path, &target);
        if (!rc)
            rc = bfpilot_ntfs_list_entries(path, target.id, add_entry, &list);
    }
    text(&list, "]");
#ifdef BFPILOT_ENABLE_REMOTE_PKG_INSTALL
    if (!rc && bfpilot_ntfs_selected_root(path) && !bfpilot_ntfs_drive_editing())
        text(&list, ",\"canInstallPackage\":true");
#endif
    text(&list, "}");
    if (list.error && (!rc || rc == -ECANCELED))
        rc = list.error;
    int sent = rc ? image_error(req, rc) : send_json(req, list.data, list.length);
    free(list.data);
    return sent;
}

static int stat_request(const http_request_t *req, const char *path) {
    struct bfntfs_entry entry;
    int rc = bfpilot_ntfs_resolve(path, &entry);
    if (rc)
        return image_error(req, rc);
    struct bfntfs_info space;
    int has_space = 0;
    size_t root = bfpilot_ntfs_root_length(path, 0);
    if (root && (!path[root] || !strcmp(path + root, "/"))) {
        rc = bfpilot_ntfs_mount_space(path, &space);
        if (rc == -ESTALE)
            return image_error(req, rc);
        has_space = !rc;
    }
    struct listing stat = {0};
    text(&stat, "{\"ok\":true,\"readOnly\":true,\"protocol\":\"ntfs\",\"path\":");
    quoted(&stat, path, strlen(path));
    if (entry.kind == BFNTFS_DIRECTORY && bfpilot_ntfs_folder_creation_enabled())
        text(&stat, ",\"canMkdir\":true,\"canUpload\":true");
    char metadata[180];
    snprintf(metadata, sizeof(metadata),
             ",\"dir\":%s,\"mode\":%u,\"size\":%" PRIu64 ",\"mtime\":%" PRId64,
             entry.kind == BFNTFS_DIRECTORY ? "true" : "false",
             entry.kind == BFNTFS_DIRECTORY ? 0555u : 0444u, entry.size, entry.modified);
    text(&stat, metadata);
    if (has_space) {
        uint64_t total = space.volume_bytes - space.volume_bytes % space.cluster_bytes;
        snprintf(metadata, sizeof(metadata),
                 ",\"statvfs\":true,\"totalBytes\":%" PRIu64 ",\"freeBytes\":%" PRIu64
                 ",\"availableBytes\":0}", total, space.free_bytes);
        text(&stat, metadata);
    } else {
        text(&stat, ",\"statvfs\":false}");
    }
    int sent = stat.error ? image_error(req, stat.error) : send_json(req, stat.data, stat.length);
    free(stat.data);
    return sent;
}

static ssize_t read_chunk(const char *path, uint64_t id, char *buf, size_t offset, size_t left) {
    size_t want = left < STREAM_CHUNK ? left : STREAM_CHUNK;
    ssize_t got = bfpilot_ntfs_read_entry(path, id, offset, buf, want);
    return got >= 0 && (size_t)got != want ? -EIO : got;
}

static int stream_file(const http_request_t *req, const char *path) {
    struct bfntfs_entry entry;
    int rc = bfpilot_ntfs_resolve(path, &entry);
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
    ssize_t got = read_chunk(path, entry.id, buffer, offset, left);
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
        got = read_chunk(path, entry.id, buffer, offset, left);
    }
    free(buffer);
    return rc;
}

static int file_request(const http_request_t *req, const char *path) {
    struct bfpilot_ntfs_lease *lease;
    int rc = bfpilot_ntfs_lease_acquire(path, &lease);
    if (rc)
        return image_error(req, rc);
    int result = stream_file(req, path);
    bfpilot_ntfs_lease_release(lease);
    return result;
}

/* Reply to a completed write with the parent folder of member under the
 * new generation, plus any extra JSON members. */
static int write_reply(const http_request_t *req, int status, const char *head, const char *member,
                       const char *generation, const char *extra) {
    char parent[sizeof(req->path)];
    const char *slash = strrchr(member, '/');
    size_t length = slash ? (size_t)(slash - member) : 0;
    size_t root = sizeof(BFPILOT_NTFS_IMAGE_ROOT) + BFPILOT_NTFS_GENERATION_LENGTH;
    if (length < root || length >= sizeof(parent))
        return image_error(req, -EINVAL);
    memcpy(parent, member, length);
    memcpy(parent + sizeof(BFPILOT_NTFS_IMAGE_ROOT), generation, BFPILOT_NTFS_GENERATION_LENGTH);
    parent[length] = 0;
    struct listing response = {0};
    text(&response, head);
    text(&response, "\"currentPath\":");
    quoted(&response, parent, length);
    if (extra)
        text(&response, extra);
    text(&response, "}");
    int result = response.error ? image_error(req, response.error)
                 : websrv_send(req->fd, status, "application/json", response.data, response.length);
    free(response.data);
    return result;
}

static const char *refusal_message(int rc) {
    switch (rc) {
    case -EBUSY: return "NTFS image is in use by a transfer or package source";
    case -EBADMSG: return "NTFS image or retained package record needs inspection";
    case -ENOTEMPTY: return "NTFS folder is not empty";
    case -EEXIST: return "A folder or file already has this name";
    case -EISDIR: return "A folder already has this name";
    case -ECANCELED: return "NTFS write was cancelled";
    default: return NULL;
    }
}

/* Send a refusal. When the attempt produced a new generation, include it
 * so the browser can continue without reopening the image. */
static int refused_write(const http_request_t *req, int rc, const char *member, const char *generation) {
    const char *message = refusal_message(rc);
    if (!generation[0]) {
        if (message)
            return route_error(req, 409, message);
        return image_error(req, rc);
    }
    int status = 409;
    if (!message) {
        status = error_status(rc, &message);
        if (status == 503)
            message = "NTFS write failed; the folder was refreshed";
    }
    char head[192];
    snprintf(head, sizeof(head), "{\"ok\":false,\"error\":\"%s\",", message);
    return write_reply(req, status, head, member, generation, NULL);
}

static int mkdir_request(const http_request_t *req, const char *path) {
    char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1];
    struct bfpilot_ntfs_mkdir_detail detail;
    int rc = bfpilot_ntfs_mkdir(path, generation, &detail);
    bfpilot_log("ntfs mkdir rc=%d stage=%s euid=%ld image_uid=%ld image_mode=%o "
                "registry_errno=%d registry_uid=%ld registry_mode=%o path=%s generation=%s",
                rc, detail.stage ? detail.stage : "", detail.euid, detail.image_uid,
                detail.image_mode, detail.registry_errno, detail.registry_uid,
                detail.registry_mode, path, generation);
    if (rc)
        return refused_write(req, rc, path, generation);
    return write_reply(req, 200, "{\"ok\":true,", path, generation, NULL);
}

int bfpilot_ntfs_delete_request(const http_request_t *req, const char *path, int recursive) {
    char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1];
    const char *stage = "";
    int rc = bfpilot_ntfs_remove(path, recursive, generation, &stage);
    bfpilot_log("ntfs delete rc=%d stage=%s recursive=%d path=%s generation=%s",
                rc, stage, recursive, path, generation);
    if (rc)
        return refused_write(req, rc, path, generation);
    return write_reply(req, 200, "{\"ok\":true,\"verb\":\"delete\",", path, generation, NULL);
}

int bfpilot_ntfs_rename_request(const http_request_t *req, const char *path, const char *target) {
    char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1];
    const char *stage = "";
    int rc = bfpilot_ntfs_rename(path, target, generation, &stage);
    bfpilot_log("ntfs rename rc=%d stage=%s path=%s target=%s generation=%s",
                rc, stage, path, target, generation);
    if (rc)
        return refused_write(req, rc, path, generation);
    /* Report the destination under the new generation too. */
    char moved[sizeof(req->path)];
    size_t length = strlen(target);
    if (length >= sizeof(moved))
        return image_error(req, -ENAMETOOLONG);
    memcpy(moved, target, length + 1);
    memcpy(moved + sizeof(BFPILOT_NTFS_IMAGE_ROOT), generation, BFPILOT_NTFS_GENERATION_LENGTH);
    struct listing extra = {0};
    text(&extra, ",\"dst\":");
    quoted(&extra, moved, length);
    append(&extra, "", 1);
    int reply = extra.error ? image_error(req, extra.error)
                : write_reply(req, 200, "{\"ok\":true,", path, generation, extra.data);
    free(extra.data);
    return reply;
}

int bfpilot_ntfs_write_status(const http_request_t *req, int rc, const char *member, const char *generation) {
    return refused_write(req, rc, member, generation);
}

/* Report, choose or clear the NTFS volume (an image file or disk on console
 * storage). Choosing opens it first and records the partition it found. */
static int volume_request(const http_request_t *req) {
    char path[1024], flag[8], opened_id[BFPILOT_NTFS_GENERATION_LENGTH + 1] = "";
    char root[128];
    if (!strcmp(req->method, "POST") &&
        bfpilot_form_arg_raw(req->query, "enableWrites", root, sizeof(root))) {
        int rc = bfpilot_ntfs_enable_writes(root);
        bfpilot_log("ntfs: enable writes rc=%d", rc);
        if (rc == -EBUSY)
            return route_error(req, 409, "Close WFM and finish any active transfers before enabling NTFS writes.");
        if (rc == -ETXTBSY)
            return route_error(req, 409, "A package was installed from this drive and the PS5 may still read it. Writing stays off until 24 hours after the last read.");
        if (rc == -ESTALE || rc == -EINVAL)
            return route_error(req, 409, "Open this NTFS drive again before enabling writes.");
        if (rc) return route_error(req, 409, "This drive cannot be safely opened for writing. Check it on a PC.");
    } else if (!strcmp(req->method, "POST")) {
        unsigned partition = 0;
        int clear = bfpilot_form_arg_raw(req->query, "clear", flag, sizeof(flag)) && !strcmp(flag, "1");
        int chosen = bfpilot_form_arg_raw(req->query, "path", path, sizeof(path));
        if (clear == chosen)
            return route_error(req, 400, "Give a path to open or clear=1");
        if (chosen && (!bfpilot_path_is_safe(path) || bfpilot_ntfs_path(path) ||
                       !strncmp(path, "/smb", 4) || !strncmp(path, "/net", 4)))
            return route_error(req, 400, "Choose an image file or disk on console storage");
        int writable = bfpilot_form_arg_raw(req->query, "writable", flag, sizeof(flag)) && !strcmp(flag, "1");
        char slot[8];
        int rc;
        if (chosen && bfpilot_ntfs_drive_path(path) &&
            bfpilot_form_arg_raw(req->query, "partition", slot, sizeof(slot))) {
            char *end;
            unsigned long number = strtoul(slot, &end, 10);
            partition = (unsigned)number;
            rc = !*slot || *end || number > 127 ? -EINVAL : bfpilot_ntfs_select_drive(path, partition, opened_id);
        } else {
            rc = bfpilot_ntfs_select_volume(chosen ? path : NULL, writable, &partition);
        }
        bfpilot_log("ntfs volume select rc=%d path=%s writable=%d partition=%u",
                    rc, chosen ? path : "(clear)", writable, partition);
        switch (rc) {
        case 0: break;
        case -EPERM: return route_error(req, 409, "The NTFS volume is fixed by the test environment");
        case -EBUSY: return route_error(req, 409, "A package source is using the NTFS volume; wait for it to finish");
        case -EAGAIN: return route_error(req, 409, "Finish or cancel the active task first");
        case -ENOENT: return route_error(req, 404, "File not found");
        case -EACCES: return route_error(req, 403, "Permission denied opening the file");
        case -EROFS: return route_error(req, 400, "NTFS drives can only be read");
        case -EIO: case -ENXIO: return route_error(req, 503, "The drive could not be read");
        case -ENOTSUP: return route_error(req, 400, "Choose a regular image file");
        case -EINVAL: return route_error(req, 400, "No NTFS volume was found in this file");
        default: return route_error(req, 503, "Could not save the NTFS volume choice");
        }
    } else if (strcmp(req->method, "GET") && !is_head(req)) {
        return route_error(req, 405, "Use GET or POST");
    }
    struct listing reply = {0};
    int writable = 0;
    int rc = bfpilot_ntfs_selected_volume(path, &writable);
    text(&reply, "{\"ok\":true,\"root\":\"" BFPILOT_NTFS_IMAGE_ROOT "\",\"selected\":");
    if (rc) {
        text(&reply, "false");
    } else {
        text(&reply, "true,\"path\":");
        quoted(&reply, path, strlen(path));
        if (*opened_id) {
            text(&reply, ",\"openedGeneration\":");
            quoted(&reply, opened_id, strlen(opened_id));
        }
        text(&reply, writable ? ",\"writable\":true" : ",\"writable\":false");
    }
    text(&reply, "}");
    if (reply.error) {
        free(reply.data);
        return route_error(req, 503, "NTFS volume reply failed");
    }
    int sent = send_json(req, reply.data, reply.length);
    free(reply.data);
    return sent;
}

static int add_drive(const struct bfpilot_ntfs_drive *drive, void *context) {
    struct listing *reply = context;
    char numbers[96];
    text(reply, reply->data[reply->length - 1] == '[' ? "{\"path\":" : ",{\"path\":");
    quoted(reply, drive->path, strlen(drive->path));
    text(reply, ",\"generation\":");
    quoted(reply, drive->generation, strlen(drive->generation));
    snprintf(numbers, sizeof(numbers), ",\"partition\":%u,\"size\":%llu}", drive->partition,
             (unsigned long long)drive->bytes);
    text(reply, numbers);
    return reply->error ? -ENOMEM : 0;
}

/* Discovery reads metadata only. Never select a volume as a side effect. */
static int drives_request(const http_request_t *req) {
    if (strcmp(req->method, "GET"))
        return route_error(req, 405, "Use GET");
    struct listing reply = {0};
    text(&reply, "{\"ok\":true,\"drives\":[");
    bfpilot_log("ntfs drives: looking");
    int failed = reply.error ? -ENOMEM : bfpilot_ntfs_find_drives(add_drive, &reply);
    bfpilot_log("ntfs drives: done rc=%d", failed);
    char end[32];
    snprintf(end, sizeof(end), "],\"failed\":%d}", failed < 0 ? 0 : failed);
    text(&reply, end);
    if (failed < 0 || reply.error) {
        free(reply.data);
        return route_error(req, 503, "The NTFS drives could not be listed");
    }
    int sent = send_json(req, reply.data, reply.length);
    free(reply.data);
    return sent;
}

int bfpilot_ntfs_route(const http_request_t *req, int *result) {
    if (!strcmp(req->path, "/api/fs/ntfs/drives")) {
        *result = drives_request(req);
        return 1;
    }
    if (!strcmp(req->path, "/api/fs/ntfs/volume")) {
        *result = volume_request(req);
        return 1;
    }
    char query_path[sizeof(req->path)];
    int file = bfpilot_ntfs_file_url(req->path);
    int list = !strcmp(req->path, "/api/fs/list");
    int stat = !strcmp(req->path, "/api/fs/stat");
    int mkdir = !strcmp(req->path, "/api/fs/mkdir");
    const char *path = file ? req->path + 3 : query_path;
    if (!file && ((!list && !stat && !mkdir) ||
        !bfpilot_form_arg_raw(req->query, "path", query_path, sizeof(query_path))))
        return 0;
    const char *suffix = after_root(path);
    if (!suffix)
        return 0;
    if (mkdir) {
        *result = strcmp(req->method, "POST") ? route_error(req, 405, "NTFS folder creation requires POST")
                                               : mkdir_request(req, path);
        return 1;
    }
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
    if (file)
        *result = file_request(req, path);
    else if (list)
        *result = listing_request(req, path, suffix);
    else
        *result = stat_request(req, path);
    atomic_fetch_sub(&active_requests, 1);
    return 1;
}
