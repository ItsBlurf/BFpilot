#include <assert.h>
#include <sys/file.h>
#include "ntfs_mount.h"
#include "websrv_lite.c"

/* Platform services outside the tested dispatcher fail if reached. */
int unused_stub(void) { abort(); }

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

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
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
