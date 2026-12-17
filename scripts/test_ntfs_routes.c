#include <assert.h>
#include <sys/file.h>
#include "ntfs_mount.h"
#include "pkg_source_journal.h"
#include "websrv_lite.c"

/* Platform services outside the tested dispatcher fail if reached. */
int unused_stub(void) { abort(); }
void bfpilot_platform_go_home(void) { abort(); }
int bfpilot_features_script(const http_request_t *req) { (void)req; return -1; }
int bfpilot_extras_route(const http_request_t *req, const char *data, size_t n,
                         size_t length, int *result) {
    (void)data; (void)n; (void)length; (void)result;
    assert(!strncmp(req->path, "/fs/", 4) || !strncmp(req->path, "/api/fs/", 8));
    return 0;
}
void bfpilot_log(const char *format, ...) { (void)format; }

void bfpilot_diag_mark_first_http(const char *method, const char *path) {
    (void)method;
    (void)path;
}

int fs_request(const http_request_t *req, const char *path) {
    if (!bfpilot_path_is_safe(path + 3))
        return websrv_send_error_json(req->fd, 400, "unsafe path");
    abort();
}

static char response[2 * 1024 * 1024];
static char *body;
static size_t body_size;

static void request(const char *method, const char *target, const char *extra, int expected) {
    char wire[4096], status[32];
    int fds[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, fds));
    struct timeval timeout = {.tv_sec = 5};
    assert(!setsockopt(fds[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
    client_arg_t *arg = malloc(sizeof(*arg));
    assert(arg);
    arg->fd = fds[1];
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, client_thread, arg));
    int size = snprintf(wire, sizeof(wire), "%s %s HTTP/1.1\r\nHost: localhost\r\n"
                        "Connection: close\r\n%s\r\n", method, target, extra ? extra : "");
    assert(size > 0 && size < (int)sizeof(wire));
    assert(write(fds[0], wire, (size_t)size) == size);
    size_t used = 0;
    while (1) {
        ssize_t got = read(fds[0], response + used, sizeof(response) - used - 1);
        assert(got >= 0);
        if (!got)
            break;
        used += (size_t)got;
        assert(used < sizeof(response) - 1);
    }
    assert(!close(fds[0]) && !pthread_join(worker, NULL));
    response[used] = '\0';
    snprintf(status, sizeof(status), "HTTP/1.1 %d ", expected);
    if (strncmp(response, status, strlen(status)))
        fprintf(stderr, "%s %s returned %.300s, expected %s\n",
                method, target, response, status);
    assert(!strncmp(response, status, strlen(status)));
    body = strstr(response, "\r\n\r\n");
    assert(body);
    body += 4;
    body_size = used - (size_t)(body - response);
}

static void expect_space(const char *total, const char *free_bytes) {
    char capacity[100];
    snprintf(capacity, sizeof(capacity), "\"statvfs\":true,\"totalBytes\":%s,\"freeBytes\":%s,\"availableBytes\":0}",
             total, free_bytes);
    assert(strstr(body, capacity) && strstr(body, "\"readOnly\":true"));
}

static void test_stream_lease(const char *target, const char *path) {
    int fds[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, fds));
    int capacity = 4096;
    struct timeval timeout = {.tv_sec = 5};
    assert(!setsockopt(fds[1], SOL_SOCKET, SO_SNDBUF, &capacity, sizeof(capacity)));
    assert(!setsockopt(fds[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
    client_arg_t *arg = malloc(sizeof(*arg));
    assert(arg);
    arg->fd = fds[1];
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, client_thread, arg));
    char wire[512];
    int size = snprintf(wire, sizeof(wire),
                        "GET %s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n", target);
    assert(size > 0 && (size_t)size < sizeof(wire) && write(fds[0], wire, (size_t)size) == size);
    assert(read(fds[0], wire, 1) == 1 && wire[0] == 'H');
    int writer = open(path, O_RDWR);
    assert(writer >= 0);
    assert(flock(writer, LOCK_EX | LOCK_NB) == -1 && errno == EWOULDBLOCK);
    assert(!close(fds[0]) && !pthread_join(worker, NULL));
    assert(!flock(writer, LOCK_EX | LOCK_NB) && !close(writer));
}

static void mkdir_url(char out[160], const char *generation, const char *name) {
    snprintf(out, 160, "/api/fs/mkdir?path=/%%40ntfs-image/%s/%s", generation, name);
}

static void new_generation(char generation[33]) {
    const char *next = strstr(body, "\"currentPath\":\"/@ntfs-image/");
    assert(next);
    next += strlen("\"currentPath\":\"/@ntfs-image/");
    assert(strspn(next, "0123456789abcdef") == 32 && next[32] == '"');
    assert(memcmp(generation, next, 32));
    memcpy(generation, next, 32);
}

struct memory_source {
    const char *data;
    size_t left;
};

static ptrdiff_t memory_fill(void *context, void *out, size_t size) {
    struct memory_source *source = context;
    size_t n = size < source->left ? size : source->left;
    memcpy(out, source->data, n);
    source->data += n;
    source->left -= n;
    return (ptrdiff_t)n;
}

static void member(char out[256], const char *generation, const char *name) {
    snprintf(out, 256, "/@ntfs-image/%s/%s", generation, name);
}

static int upload_text(char generation[33], const char *name, const char *text) {
    char path[256], next[33];
    const char *stage;
    struct memory_source memory = {text, strlen(text)};
    struct bfpilot_ntfs_file_source source = {strlen(text), memory_fill, &memory, 0};
    member(path, generation, name);
    int rc = bfpilot_ntfs_upload(path, &source, next, &stage);
    if (next[0])
        memcpy(generation, next, 33);
    return rc;
}

static ptrdiff_t unread_fill(void *context, void *out, size_t size) {
    (void)context; (void)out; (void)size;
    assert(!"an upload refused for space must not read its body");
    return -1;
}

/* With free space measured for this image, an upload that cannot fit is
 * refused before its body is read; replacing a large enough file is not. */
static void test_space_refusal(char generation[33]) {
    char path[256], root[64], next[33];
    const char *stage;
    struct bfntfs_info space;
    snprintf(root, sizeof(root), "/@ntfs-image/%s", generation);
    assert(!bfpilot_ntfs_mount_space(root, &space) && space.free_bytes);
    struct bfpilot_ntfs_file_source big = {space.free_bytes + 1024 * 1024, unread_fill, NULL, 0};
    member(path, generation, "too big.bin");
    assert(bfpilot_ntfs_upload(path, &big, next, &stage) == -ENOSPC && !strcmp(stage, "space") && !next[0]);
    struct bfntfs_entry entry;
    assert(bfpilot_ntfs_resolve(path, &entry) == -ENOENT);
}

static void expect_text(const char *generation, const char *name, const char *text) {
    char path[256];
    struct bfntfs_entry entry;
    member(path, generation, name);
    assert(!bfpilot_ntfs_resolve(path, &entry) && entry.size == strlen(text));
    char buffer[256];
    assert(bfpilot_ntfs_read_entry(path, entry.id, 0, buffer, sizeof(buffer)) == (ssize_t)strlen(text));
    assert(!memcmp(buffer, text, strlen(text)));
}

static int mount_write(int (*operation)(const char *, const char *, char *, const char **),
                       char generation[33], const char *name, const char *target) {
    char path[256], destination[256], next[33];
    const char *stage;
    member(path, generation, name);
    member(destination, generation, target);
    int rc = operation(path, destination, next, &stage);
    if (next[0])
        memcpy(generation, next, 33);
    return rc;
}

static int remove_one(const char *path, const char *unused, char *next, const char **stage) {
    (void)unused;
    return bfpilot_ntfs_remove(path, 0, next, stage);
}

static int remove_tree(const char *path, const char *unused, char *next, const char **stage) {
    (void)unused;
    return bfpilot_ntfs_remove(path, 1, next, stage);
}

static void make_folder(char generation[33], const char *name) {
    char path[256];
    struct bfpilot_ntfs_mkdir_detail detail;
    member(path, generation, name);
    assert(!bfpilot_ntfs_mkdir(path, generation, &detail));
}

/* Mount-level writes used by the upload, delete and rename routes. */
static void test_file_writes(char generation[33], const char *journal) {
    char path[256];
    struct bfntfs_entry entry;
    assert(!upload_text(generation, "note.txt", "first version"));
    expect_text(generation, "note.txt", "first version");
    assert(!upload_text(generation, "note.txt", "second"));
    expect_text(generation, "note.txt", "second");
    assert(upload_text(generation, "New folder", "x") == -EISDIR);
    test_space_refusal(generation);

    make_folder(generation, "Tree");
    make_folder(generation, "Tree/Inner 収");
    assert(!upload_text(generation, "Tree/Inner 収/deep.txt", "deep"));
    assert(!upload_text(generation, "Tree/top.txt", "top"));
    assert(mount_write(bfpilot_ntfs_rename, generation, "note.txt", "Tree/note.txt") == 0);
    expect_text(generation, "Tree/note.txt", "second");
    assert(mount_write(bfpilot_ntfs_rename, generation, "Tree", "Tree/Inner 収/Tree") == -EINVAL);
    assert(mount_write(bfpilot_ntfs_rename, generation, "Tree/top.txt", "Tree/note.txt") == -EEXIST);
    assert(mount_write(bfpilot_ntfs_rename, generation, "Tree/top.txt", "Tree/Top renamed.txt") == 0);
    expect_text(generation, "Tree/Top renamed.txt", "top");

    /* A retained package record for this image blocks every write. */
    char source[96];
    snprintf(source, sizeof(source), "/@ntfs-image/%s/synthetic.pkg", generation);
    bfpilot_pkg_source_stamp_t stamp = {.size = 8192, .inode = 12, .mtime_sec = 123};
    memcpy(stamp.header, "CNT", 4);
    memcpy(stamp.header + 0x40, "EP0000-PPSA99991_00-OWNEDPKGTEST0000", 32);
    bfps_put64(stamp.header + 0x430, 8192);
    unsigned char record[BFPS_SOURCE_JOURNAL_MAX];
    size_t record_size;
    assert(!bfps_journal_encode("0123456789abcdef0123456789abcdef", (uint64_t)time(NULL), source, &stamp,
                                record, sizeof(record), &record_size));
    assert(!mkdir(BFPILOT_PKG_SOURCE_DIRECTORY, 0700));
    int fd = open(journal, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0 && write(fd, record, record_size) == (ssize_t)record_size && !close(fd));
    char before[33];
    memcpy(before, generation, sizeof(before));
    assert(upload_text(generation, "blocked.txt", "no") == -EBUSY);
    assert(mount_write(remove_tree, generation, "Tree", "") == -EBUSY);
    assert(mount_write(bfpilot_ntfs_rename, generation, "Tree", "Moved") == -EBUSY);
    assert(!memcmp(before, generation, sizeof(before)));
    assert(!unlink(journal) && !rmdir(BFPILOT_PKG_SOURCE_DIRECTORY));

    assert(mount_write(remove_one, generation, "Tree", "") == -ENOTEMPTY);
    assert(mount_write(remove_tree, generation, "Tree", "") == 0);
    member(path, generation, "Tree");
    assert(bfpilot_ntfs_resolve(path, &entry) == -ENOENT);
    assert(mount_write(remove_one, generation, "New folder", "") == 0);
    member(path, generation, "");
    path[strlen(path) - 1] = 0;
    {
        char next[33];
        const char *stage;
        assert(bfpilot_ntfs_remove(path, 1, next, &stage) == -EINVAL);
    }
    puts("PASS NTFS upload overwrite, rename, move, guarded refusal, recursive delete and root protection");
}

static void test_mkdir(const char *image_path) {
    const char token[] = "0123456789abcdef0123456789abcdef";
    const char journal[] = BFPILOT_PKG_SOURCE_DIRECTORY "/0123456789abcdef0123456789abcdef.src";
    char generation[33], initial[33], target[160], source[96], list[160];
    struct bfntfs_entry entry;
    assert(!bfpilot_ntfs_mount_root(generation, &entry));
    memcpy(initial, generation, sizeof(initial));
    mkdir_url(target, generation, "New%20folder");
    request("POST", target, NULL, 403);
    assert(!setenv("BFPILOT_NTFS_IMAGE_WRITABLE", "1", 1));
    request("GET", target, NULL, 405);

    int reader = open(image_path, O_RDONLY);
    assert(reader >= 0 && !flock(reader, LOCK_SH | LOCK_NB));
    request("POST", target, NULL, 409);
    assert(strstr(body, "in use") && !close(reader));

    snprintf(source, sizeof(source), "/@ntfs-image/%s/synthetic.pkg", generation);
    bfpilot_pkg_source_stamp_t stamp = {.size = 8192, .inode = 12, .mtime_sec = 123};
    memcpy(stamp.header, "\177CNT", 4);
    memcpy(stamp.header + 0x40, "EP0000-PPSA99991_00-OWNEDPKGTEST0000", 32);
    bfps_put64(stamp.header + 0x430, 8192);
    unsigned char data[BFPS_SOURCE_JOURNAL_MAX];
    size_t size;
    assert(!bfps_journal_encode(token, (uint64_t)time(NULL), source, &stamp, data, sizeof(data), &size));
    assert(!mkdir(BFPILOT_PKG_SOURCE_DIRECTORY, 0700));
    int fd = open(journal, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0 && write(fd, data, size) == (ssize_t)size && !close(fd));
    request("POST", target, NULL, 409);
    assert(strstr(body, "package source"));
    fd = open(journal, O_WRONLY | O_TRUNC);
    assert(fd >= 0 && write(fd, "bad", 3) == 3 && !close(fd));
    request("POST", target, NULL, 409);
    assert(strstr(body, "needs inspection"));
    assert(!bfpilot_ntfs_mount_root(generation, &entry) && !strcmp(initial, generation));

    assert(!bfps_journal_encode(token, 1, source, &stamp, data, sizeof(data), &size));
    fd = open(journal, O_WRONLY | O_TRUNC);
    assert(fd >= 0 && write(fd, data, size) == (ssize_t)size && !close(fd));
    request("POST", target, NULL, 200);
    new_generation(generation);
    snprintf(list, sizeof(list), "/api/fs/list?path=/%%40ntfs-image/%s", initial);
    request("GET", list, NULL, 409);
    snprintf(list, sizeof(list), "/api/fs/list?path=/%%40ntfs-image/%s", generation);
    request("GET", list, NULL, 200);
    assert(strstr(body, "\"canMkdir\":true") && strstr(body, "New folder"));
    mkdir_url(target, generation, "new%20folder");
    request("POST", target, NULL, 409);
    assert(strstr(body, "already has this name"));
    new_generation(generation);
    snprintf(list, sizeof(list), "/api/fs/list?path=/%%40ntfs-image/%s/New%%20folder", generation);
    request("GET", list, NULL, 200);
    assert(!unlink(journal) && !rmdir(BFPILOT_PKG_SOURCE_DIRECTORY));
    puts("PASS folder creation HTTP, durable package exclusion, new generation and duplicate recovery");
    test_file_writes(generation, journal);
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    if (argc == 3 && !strcmp(argv[1], "mkdir")) {
        test_mkdir(argv[2]);
        return 0;
    }
    assert(argc == 2 || argc == 6);
    const char *root_query = "/api/fs/list?path=%2F%40ntfs-image";
    if (argc == 2) {
        if (!strcmp(argv[1], "generation")) {
            request("GET", root_query, NULL, 200);
            puts(body);
            return 0;
        }
        request("GET", root_query, NULL, atoi(argv[1]));
        return 0;
    }
    /* The first browse can happen while the configured image is absent. */
    char offline[4096];
    int offline_size = snprintf(offline, sizeof(offline), "%s.offline", argv[1]);
    assert(offline_size > 0 && (size_t)offline_size < sizeof(offline));
    assert(!rename(argv[1], offline));
    request("GET", root_query, NULL, 404);
    assert(!rename(offline, argv[1]));
    request("GET", root_query, NULL, 200);
    assert(strstr(body, "\"readOnly\":true") && strstr(body, "\"protocol\":\"ntfs\""));
    assert(strstr(body, "\"displayName\":\"NTFS image\""));
    const char *name = strstr(body, "\"name\":\"");
    assert(name);
    name += strlen("\"name\":\"");
    char generation[33];
    memcpy(generation, name, 32);
    generation[32] = '\0';
    assert(strspn(generation, "0123456789abcdef") == 32 && name[32] == '"');
    assert(!strstr(body, argv[1]));

    char file[180], list[180], stat[180];
    char copy_source[180], value[180], parameters[220];
    snprintf(copy_source, sizeof(copy_source), "/@ntfs-image/%s/Résumé.txt", generation);
    assert(bfpilot_ntfs_root_length(copy_source, 1) == strlen("/@ntfs-image/") + 32);
    snprintf(parameters, sizeof(parameters), "src=/@ntfs-image/%s/%%F3%%B0%%82%%80.txt", generation);
    assert(bfpilot_form_arg(parameters, "src", value, sizeof(value)));
    assert(strstr(value, "\xf3\xb0\x82\x80.txt") && bfpilot_ntfs_root_length(value, 1));
    snprintf(value, sizeof(value), "/@ntfs-image/%s/../outside", generation);
    assert(!bfpilot_ntfs_root_length(value, 1));
    snprintf(value, sizeof(value), "/@ntfs-image/%s", generation);
    assert(!bfpilot_ntfs_root_length(value, 1) && bfpilot_ntfs_root_length(value, 0));
    struct bfntfs_entry source;
    assert(!bfpilot_ntfs_resolve(copy_source, &source) && source.kind == BFNTFS_FILE);
    snprintf(list, sizeof(list), "%s%%2F%s", root_query, generation);
    request("GET", list, NULL, 200);
    assert(strstr(body, "Résumé.txt") && strstr(body, "Music-🎵.bin"));
    char root_stat[180];
    snprintf(root_stat, sizeof(root_stat), "/api/fs/stat?path=%%2F%%40ntfs-image%%2F%s%%2F", generation);
    request("GET", root_stat, NULL, 200);
    expect_space(argv[3], argv[4]);
    request("GET", root_stat, NULL, 200);
    expect_space(argv[3], argv[4]);
    snprintf(stat, sizeof(stat), "/api/fs/stat?path=%%2F%%40ntfs-image%%2F%s%%2FR%%C3%%A9sum%%C3%%A9.txt", generation);
    request("GET", stat, NULL, 200);
    assert(strstr(body, "\"size\":15") && strstr(body, "\"readOnly\":true"));
    assert(strstr(body, "\"statvfs\":false") && !strstr(body, "\"freeBytes\""));
    request("HEAD", stat, NULL, 200);
    assert(!body_size);

    snprintf(file, sizeof(file), "/fs/%%40ntfs-image/%s/R%%C3%%A9sum%%C3%%A9.txt", generation);
    request("GET", file, NULL, 200);
    assert(body_size == 15 && !memcmp(body, "abc fixture xyz", 15));
    assert(strstr(response, "Content-Security-Policy: default-src 'none'; sandbox\r\n"));
    request("HEAD", file, NULL, 200);
    assert(!body_size && strstr(response, "Content-Length: 15\r\n"));
    request("GET", file, "Range: bytes=4-10\r\n", 206);
    assert(body_size == 7 && !memcmp(body, "fixture", 7) &&
           strstr(response, "Content-Range: bytes 4-10/15\r\n"));
    request("GET", file, "Range: bytes=99-\r\n", 416);
    assert(!body_size && strstr(response, "Content-Range: bytes */15\r\n"));
    request("POST", file, NULL, 405);

    snprintf(file, sizeof(file), "/fs/@ntfs-image/%s/Music-%%F0%%9F%%8E%%B5.bin", generation);
    request("GET", file, NULL, 200);
    assert(body_size == 1048576);
    for (size_t i = 0; i < body_size; ++i)
        assert((unsigned char)body[i] == (unsigned char)i);
    test_stream_lease(file, argv[1]);

    int index = snprintf(file, sizeof(file), "/fs/@ntfs-image/%s/../escaped", generation);
    assert(index > 0 && (size_t)index < sizeof(file));
    request("GET", file, NULL, 400);
    request("GET", "/fs/@ntfs-image/00000000000000000000000000000000", NULL, 409);
    request("GET", "/fs//./@NtFs-ImAgE", NULL, 400);
    assert(!bfpilot_path_is_safe(BFPILOT_NTFS_IMAGE_ROOT));
    assert(!bfpilot_path_is_safe("//./@NTFS-image/anything"));
    assert(bfpilot_path_is_safe("/@ntfs-image-example/anything"));

    /* Ensure the old generation never silently rebinds to a new regular image. */
    assert(!rename(argv[2], argv[1]));
    assert(bfpilot_ntfs_stat_entry(copy_source, source.id, &source) == -ESTALE);
    request("GET", list, NULL, 409);
    request("GET", stat, NULL, 409);
    request("GET", root_stat, NULL, 409);
    request("GET", root_query, NULL, 200);
    name = strstr(body, "\"name\":\"");
    assert(name);
    name += strlen("\"name\":\"");
    assert(memcmp(generation, name, 32));
    unsigned char wrong = 0;
    assert(bfpilot_ntfs_read_entry(copy_source, source.id, 0, &wrong, 1) == -ESTALE);
    assert(bfpilot_ntfs_stat_entry(copy_source, source.id, &source) == -ESTALE);
    snprintf(root_stat, sizeof(root_stat), "/api/fs/stat?path=%%2F%%40ntfs-image%%2F%.32s", name);
    snprintf(file, sizeof(file), "/fs/%%40ntfs-image/%.32s/R%%C3%%A9sum%%C3%%A9.txt", name);
    request("GET", root_stat, NULL, 200);
    expect_space(argv[3], argv[5]);
    request("GET", file, NULL, 200);
    assert(body_size == 15 && !memcmp(body, "abc fixture xyz", 15));
    request("GET", list, NULL, 409);
    puts("PASS HTTP browse, ranges, reconnect and exact generation-scoped read-only capacity");
}
