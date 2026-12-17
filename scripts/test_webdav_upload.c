/* Run against an owned WebDAV fixture with BFPILOT_NET_DIR set to scratch.
 * mutating.bin changes revision on its first GET while keeping size and mtime.
 * move-changed.bin changes before DELETE and move-unconfirmed.bin returns 207
 * after publication. move-weak.bin has no strong validator. */
#include <assert.h>
#ifdef BFPILOT_NET_DIR
#define BFPILOT_UPLOAD_RECEIPT_DIR BFPILOT_NET_DIR "/upload-receipts"
#endif
#include <sys/stat.h>
#include <unistd.h>
#include "../src/remote_io.h"
static ssize_t test_readback(bfpilot_io_file_t *file, void *data, size_t size);
#define bfpilot_io_read test_readback
static int fail_directory_sync, no_hardlink;
static int test_fsync(int fd);
static int test_linkat(int from_dir, const char *from, int to_dir, const char *to, int flags);
#define fsync test_fsync
#define bfpilot_fs_linkat test_linkat
#include "../src/transfer.c"
__attribute__((weak)) void bfpilot_notify_job(const char *title, const char *detail, long elapsed_ms) { (void)title; (void)detail; (void)elapsed_ms; }
#undef bfpilot_fs_linkat
#undef fsync
#undef bfpilot_io_read

/* Only disturb the bytes returned by a remote destination. The source
 * remains a real local file. A same-size mismatch must not pass as a move. */
enum { EXACT, CORRUPT, UNREADABLE };
static int readback_fault, remote_reads;
static ssize_t test_readback(bfpilot_io_file_t *file, void *data, size_t size) {
  if (bfpilot_io_local_fd(file) >= 0) return bfpilot_io_read(file, data, size);
  ++remote_reads;
  if (readback_fault == UNREADABLE) return -EIO;
  ssize_t n = bfpilot_io_read(file, data, size);
  if (n > 0 && readback_fault == CORRUPT) ((unsigned char *)data)[0] ^= 1;
  return n;
}

static int test_linkat(int from_dir, const char *from, int to_dir, const char *to, int flags) {
  if (no_hardlink) {
    errno = ENOTSUP;
    return -1;
  }
  return linkat(from_dir, from, to_dir, to, flags);
}

static int test_fsync(int fd) {
  struct stat info;
  if (fail_directory_sync && !fstat(fd, &info) && S_ISDIR(info.st_mode)) {
    errno = EIO;
    return -1;
  }
  return fsync(fd);
}

static int response_status, drop_response;
static char response[4096];

void bfpilot_log(const char *format, ...) { (void)format; }
void bfpilot_search_mark_stale(const char *reason) { (void)reason; }
void websrv_conn_set_keep_alive(int keep_alive) { (void)keep_alive; }

int websrv_get_query_arg(const http_request_t *req, const char *name,
                         char *out, size_t size) {
  return bfpilot_form_arg(req->query, name, out, size);
}

int websrv_send(int fd, int status, const char *mime, const void *data, size_t size) {
  (void)fd;
  assert(!strcmp(mime, "application/json") && size < sizeof(response));
  response_status = status;
  if(drop_response)
    return -1;
  memcpy(response, data, size);
  response[size] = 0;
  return 0;
}

static void check_receipt(const char *id, const char *state) {
  http_request_t request = {.fd = -1};
  snprintf(request.query, sizeof(request.query), "uploadId=%s", id);
  assert(upload_status_request(&request) == 0);
  char expected[80];
  snprintf(expected, sizeof(expected), "\"state\":\"%s\"", state);
  assert(response_status == 200 && strstr(response, expected));
}

static int count_child(const char *name, const struct stat *st, void *value) {
  (void)name;
  (void)st;
  (*(int *)value)++;
  return 0;
}

static int count_collection_stage(const char *name, const struct stat *st, void *value) {
  (void)st;
  if (!strncmp(name, BFPILOT_COLLECTION_STAGE_PREFIX, sizeof(BFPILOT_COLLECTION_STAGE_PREFIX) - 1))
    ++*(int *)value;
  return 0;
}

static void write_fixture(const char *path, const char *filename, const void *data, size_t size) {
  char output[256];
  assert(!join_path_checked(output, sizeof(output), path, filename));
  int fd = open(output, O_CREAT | O_EXCL | O_WRONLY, 0600);
  assert(fd >= 0 && write(fd, data, size) == (ssize_t)size && !close(fd));
}

static void check_file(bfpilot_io_t *endpoint, const char *path, const char *expected) {
  bfpilot_io_file_t *input = NULL;
  char bytes[32];
  size_t length = strlen(expected);
  assert(length < sizeof(bytes));
  assert(!bfpilot_io_open(endpoint, path, O_RDONLY, 0, &input));
  assert(bfpilot_io_read(input, bytes, sizeof(bytes)) == (ssize_t)length);
  assert(!memcmp(bytes, expected, length));
  assert(!bfpilot_io_close(input));
}

static int count_previous(const char *name, const struct stat *st, void *value) {
  (void)st;
  if (!strncmp(name, ".bfpilot-previous-", sizeof(".bfpilot-previous-") - 1))
    ++*(int *)value;
  return 0;
}

static void check_replace(const http_request_t *request, const char *root,
                          bfpilot_io_t *endpoint, const char *name, unsigned id_num,
                          int status, const char *after) {
  char final[1024], path[1024], revision[17], etag[BFPILOT_NET_ETAG_MAX];
  assert(!join_path_checked(final, sizeof(final), root, name));
  assert(!bfpilot_io_dav_file_version(endpoint, final, revision, etag));
  char id[33];
  snprintf(id, sizeof(id), "%032x", id_num);
  assert(!upload_receipt_begin(id, 8, final));
  assert(!remote_upload_request(request, id, root, final, "incoming", 8, 8, 0, 0, revision, 1));
  assert(response_status == status);
  check_receipt(id, status == 200 ? "complete" : status == 502 ? "unconfirmed" : "failed");
  if (status == 502) {
    const char *start = strstr(response, "\"path\":\"");
    assert(start);
    start += sizeof("\"path\":\"") - 1;
    const char *end = strchr(start, '"');
    assert(end && (size_t)(end - start) < sizeof(path));
    memcpy(path, start, (size_t)(end - start));
    path[end - start] = 0;
    assert(strstr(path, "/.bfpilot-previous-"));
    check_file(endpoint, path, "old123");
  }
  check_file(endpoint, final, after);
}

int main(int argc, char **argv) {
  assert(argc == 2 && strlen(argv[1]) < sizeof(((bfpilot_net_record_t *)0)->server));
  bfpilot_net_record_t record = {.protocol = "webdav", .base = "/media", .label = "Owned fixture"};
  strcpy(record.server, argv[1]);
  assert(bfpilot_net_record_save(&record, 0) == 0);
  char root[32], destination[96], cancelled[96];
  snprintf(root, sizeof(root), "/net/%s", record.id);
  snprintf(destination, sizeof(destination), "%s/destination.bin", root);
  snprintf(cancelled, sizeof(cancelled), "%s/interrupted.bin", root);
  const char *id = "12345678901234567890000000000001";
  const char *duplicate = "12345678901234567890000000000002";
  const char *interrupted = "12345678901234567890000000000003";
  size_t length = 32768;
  unsigned char payload[32768], readback[32768];
  for(size_t i = 0; i < length; i++) payload[i] = (unsigned char)i;
  http_request_t request = {.fd = -1};
  assert(upload_receipt_begin(id, length, destination) == 0);
  drop_response = 1;
  assert(remote_upload_request(&request, id, root, destination,
                               (const char *)payload, length, length, 0, 0, "", 0) == -1);
  assert(response_status == 200);
  drop_response = 0;
  check_receipt(id, "complete");

  assert(upload_receipt_begin(duplicate, 7, destination) == 0);
  assert(remote_upload_request(&request, duplicate, root, destination, "replace", 7, 7, 0, 0, "", 0) == 0);
  assert(response_status == 409);
  check_receipt(duplicate, "failed");

  int sockets[2];
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
  assert(!shutdown(sockets[1], SHUT_WR));
  request.fd = sockets[0];
  assert(upload_receipt_begin(interrupted, length, cancelled) == 0);
  assert(remote_upload_request(&request, interrupted, root, cancelled, "partial", 7, length, 0, 0, "", 0) == 0);
  check_receipt(interrupted, "failed");
  close(sockets[0]);
  close(sockets[1]);

  bfpilot_io_t *endpoint = NULL;
  assert(!bfpilot_io_endpoint(destination, &endpoint));
  bfpilot_io_file_t *file = NULL;
  assert(!bfpilot_io_open(endpoint, destination, O_RDONLY, 0, &file));
  assert(bfpilot_io_read(file, readback, length) == (ssize_t)length);
  assert(!memcmp(payload, readback, length));
  assert(!bfpilot_io_close(file));
  struct stat st;
  assert(bfpilot_io_lstat(endpoint, cancelled, &st) == -ENOENT);
  assert(!bfpilot_io_remove(endpoint, destination, 0));
  bfpilot_io_end(endpoint);

  char source_path[160] = "/tmp/bfpilot-webdav-copy-XXXXXX";
  int source = mkstemp(source_path);
  assert(source >= 0 && write(source, payload, length) == (ssize_t)length);
  assert(!close(source));
  struct copy_arg copy = {0};
  snprintf(copy.src, sizeof(copy.src), "%s", source_path);
  snprintf(copy.dst, sizeof(copy.dst), "%s", root);
  remote_reads = 0;
  assert(job_begin("copy") && remote_copy_run(&copy) == 0);
  job_end(0, NULL);
  assert(!remote_reads); /* Plain copies do not pay for an extra download. */
  assert(atomic_load(&g_job.done_files) == 1);
  assert(atomic_load(&g_job.written_bytes) == (long)length);
  char copied_path[256];
  assert(join_path_checked(copied_path, sizeof(copied_path), root,
                           path_basename(source_path)) == 0);
  assert(!bfpilot_io_endpoint(copied_path, &endpoint));
  assert(!bfpilot_io_open(endpoint, copied_path, O_RDONLY, 0, &file));
  assert(bfpilot_io_read(file, readback, length) == (ssize_t)length);
  assert(!memcmp(payload, readback, length));
  assert(!bfpilot_io_close(file));
  assert(!bfpilot_io_remove(endpoint, copied_path, 0));
  bfpilot_io_end(endpoint);

  copy.is_move = 1;
  for (int fault = CORRUPT; fault <= UNREADABLE; ++fault) {
    remote_reads = 0;
    readback_fault = fault;
    assert(job_begin("move"));
    int rc = remote_copy_run(&copy);
    assert(rc == (fault == CORRUPT ? -ESTALE : -EIO) && remote_reads > 0);
    assert(strstr(g_job.error, "source was left in place"));
    job_end(rc, NULL);
    readback_fault = EXACT;
    source = open(source_path, O_RDONLY);
    assert(source >= 0 && read(source, readback, length) == (ssize_t)length);
    assert(!memcmp(payload, readback, length) && !close(source));
    assert(!bfpilot_io_endpoint(copied_path, &endpoint));
    assert(!bfpilot_io_remove(endpoint, copied_path, 0));
    bfpilot_io_end(endpoint);
  }
  assert(job_begin("move") && remote_copy_run(&copy) == 0);
  job_end(0, NULL);
  assert(access(source_path, F_OK) && errno == ENOENT);
  assert(!bfpilot_io_endpoint(copied_path, &endpoint));
  assert(!bfpilot_io_open(endpoint, copied_path, O_RDONLY, 0, &file));
  assert(bfpilot_io_read(file, readback, length) == (ssize_t)length);
  assert(!memcmp(payload, readback, length));
  assert(!bfpilot_io_close(file));
  assert(!bfpilot_io_remove(endpoint, copied_path, 0));
  bfpilot_io_end(endpoint);

  bfpilot_net_t *net = NULL;
  bfpilot_net_config_t config;
  assert(!bfpilot_net_record_config(&record, &config) && !bfpilot_net_open(&config, &net));
  int stages = 0;
  assert(!bfpilot_net_list(net, "/.bfpilot-staging", count_child, &stages) && !stages);

  char tree[] = "/tmp/bfpilot-webdav-tree-XXXXXX";
  char nested[256], remote_file[320];
  assert(mkdtemp(tree) == tree);
  assert(!join_path_checked(nested, sizeof(nested), tree, "nested"));
  assert(!mkdir(nested, 0700));
  write_fixture(nested, "RÃƒÂ©sumÃƒÂ©.bin", payload, length);
  snprintf(copy.src, sizeof(copy.src), "%s", tree);
  assert(job_begin("move") && !remote_copy_run(&copy));
  job_end(0, NULL);
  assert(access(tree, F_OK) && errno == ENOENT);
  assert(atomic_load(&g_job.done_files) == 1);
  snprintf(remote_file, sizeof(remote_file), "/%s/nested/RÃƒÂ©sumÃƒÂ©.bin", path_basename(tree));
  assert(!bfpilot_net_stat(net, remote_file, &st));
  assert(bfpilot_net_read(net, remote_file, &st, 0, readback, length) == (ssize_t)length);
  assert(!memcmp(payload, readback, length));
  assert(bfpilot_net_remove_staged_collection(net, remote_file) == -EPERM);
  assert(!bfpilot_net_list(net, "/", count_collection_stage, &stages) && !stages);
  assert(!mkdir(tree, 0700));
  assert(job_begin("move") && remote_copy_run(&copy) == -EEXIST);
  job_end(-1, "destination already exists");
  assert(!rmdir(tree));
  assert(!bfpilot_net_stat(net, remote_file, &st));
  assert(bfpilot_net_read(net, remote_file, &st, 0, readback, length) == (ssize_t)length);
  assert(!memcmp(payload, readback, length));

  assert(!bfpilot_net_mkdir(net, "/received"));
  assert(!join_path_checked(copy.src, sizeof(copy.src), root, path_basename(tree)));
  assert(!join_path_checked(copy.dst, sizeof(copy.dst), root, "received"));
  assert(job_begin("move") && !remote_copy_run(&copy));
  job_end(0, NULL);
  snprintf(remote_file, sizeof(remote_file), "/received/%s/nested/RÃƒÂ©sumÃƒÂ©.bin", path_basename(tree));
  assert(!bfpilot_net_stat(net, remote_file, &st));
  assert(bfpilot_net_read(net, remote_file, &st, 0, readback, length) == (ssize_t)length);
  assert(!memcmp(payload, readback, length));
  assert(!bfpilot_net_mkdir(net, "/elsewhere"));
  assert(!join_path_checked(copy.src, sizeof(copy.src), root, "received"));
  assert(!join_path_checked(copy.dst, sizeof(copy.dst), root, "elsewhere"));
  assert(!bfpilot_net_mkdir(net, "/elsewhere/received"));
  assert(job_begin("move") && remote_copy_run(&copy) == -EEXIST);
  job_end(-1, "destination already exists");
  assert(!bfpilot_net_stat(net, remote_file, &st));
  assert(!bfpilot_net_list(net, "/elsewhere/received", count_child, &stages) && !stages);

  char failed_tree[] = "/tmp/bfpilot-dav-failed-tree-XXXXXX";
  char denied[256];
  assert(mkdtemp(failed_tree) == failed_tree);
  write_fixture(failed_tree, "fixture-denied.txt", payload, length);
  assert(!join_path_checked(denied, sizeof(denied), failed_tree, "fixture-denied.txt"));
  snprintf(copy.src, sizeof(copy.src), "%s", failed_tree);
  snprintf(copy.dst, sizeof(copy.dst), "%s", root);
  assert(job_begin("move") && remote_copy_run(&copy) == -ENOSPC);
  job_end(-1, "owned write denied");
  assert(!stat(denied, &st) && st.st_size == (off_t)length);
  snprintf(remote_file, sizeof(remote_file), "/%s", path_basename(failed_tree));
  assert(bfpilot_net_stat(net, remote_file, &st) == -ENOENT);
  assert(!bfpilot_net_list(net, "/", count_collection_stage, &stages) && !stages);
  assert(!unlink(denied) && !rmdir(failed_tree));

  char guarded_target[] = "/tmp/bfpilot-dav-guarded-copy-XXXXXX";
  char kept[256];
  assert(mkdtemp(guarded_target) == guarded_target);
  snprintf(copy.dst, sizeof(copy.dst), "%s", guarded_target);
  assert(!join_path_checked(copy.src, sizeof(copy.src), root, "mutating.bin"));
  assert(!join_path_checked(kept, sizeof(kept), guarded_target, "mutating.bin"));
  write_fixture(guarded_target, "mutating.bin", "keep", 4);
  copy.is_move = 0;
  copy.overwrite = 1;
  assert(job_begin("copy") && remote_copy_run(&copy) == -ESTALE);
  job_end(-1, "source changed during copy");
  FILE *original = fopen(kept, "rb");
  assert(original && fread(readback, 1, 5, original) == 4 && !fclose(original));
  assert(!memcmp(readback, "keep", 4));
  assert(!unlink(kept) && !rmdir(guarded_target));

  assert(!bfpilot_net_mkdir(net, "/copy-destination"));
  assert(!join_path_checked(copy.dst, sizeof(copy.dst), root, "copy-destination"));
  copy.overwrite = 0;
  assert(!join_path_checked(copy.src, sizeof(copy.src), root, "copy-fast.bin"));
  assert(job_begin("copy") && !remote_copy_run(&copy));
  job_end(0, NULL);
  assert(atomic_load(&g_job.copied_bytes) == 11);
  assert(!atomic_load(&g_job.read_bytes) && !atomic_load(&g_job.written_bytes));
  const char *fast = "/copy-destination/copy-fast.bin";
  assert(!bfpilot_net_stat(net, fast, &st));
  assert(bfpilot_net_read(net, fast, &st, 0, readback, 11) == 11);
  assert(!memcmp(readback, "server copy", 11));

  assert(!join_path_checked(copy.src, sizeof(copy.src), root, "copy-head.bin"));
  assert(job_begin("copy") && !remote_copy_run(&copy));
  job_end(0, NULL);
  assert(atomic_load(&g_job.copied_bytes) == 9);
  assert(!atomic_load(&g_job.read_bytes) && !atomic_load(&g_job.written_bytes));

  assert(!join_path_checked(copy.src, sizeof(copy.src), root, "copy-unavailable.bin"));
  assert(job_begin("copy") && !remote_copy_run(&copy));
  job_end(0, NULL);
  assert(atomic_load(&g_job.read_bytes) == 15 && atomic_load(&g_job.written_bytes) == 15);
  const char *fallback = "/copy-destination/copy-unavailable.bin";
  assert(!bfpilot_net_stat(net, fallback, &st));
  assert(bfpilot_net_read(net, fallback, &st, 0, readback, 15) == 15);
  assert(!memcmp(readback, "stream fallback", 15));

  assert(!join_path_checked(copy.src, sizeof(copy.src), root, "copy-uncertain.bin"));
  assert(job_begin("copy") && remote_copy_run(&copy) == -EINPROGRESS);
  job_end(-1, NULL);
  assert(strstr(g_job.error, "retained stage"));
  assert(bfpilot_net_stat(net, "/copy-destination/copy-uncertain.bin", &st) == -ENOENT);
  assert(!bfpilot_net_list(net, "/.bfpilot-staging", count_child, &stages) && stages == 1);

  char selected[256];
  assert(!bfpilot_net_mkdir(net, "/delete-owned"));
  assert(!bfpilot_net_mkdir(net, "/delete-owned/child"));
  assert(!join_path_checked(selected, sizeof(selected), root, "delete-owned/"));
  assert(!bfpilot_io_endpoint(selected, &endpoint));
  assert(job_begin("delete"));
  atomic_store(&g_job.cancel, 1);
  assert(remote_dav_delete_collection(endpoint, selected) == -ECANCELED);
  job_end(-1, "cancelled");
  assert(!bfpilot_net_stat(net, "/delete-owned/child", &st));
  assert(job_begin("delete") && !remote_dav_delete_collection(endpoint, selected));
  job_end(0, NULL);
  assert(bfpilot_net_stat(net, "/delete-owned", &st) == -ENOENT);
  assert(remote_dav_delete_collection(endpoint, root) == -EPERM);
  bfpilot_io_end(endpoint);

  assert(!bfpilot_net_mkdir(net, "/cannot-purge"));
  assert(!join_path_checked(selected, sizeof(selected), root, "cannot-purge"));
  assert(!bfpilot_io_endpoint(selected, &endpoint));
  bfpilot_dav_text_version_t tag;
  char kept_remote[512];
  assert(!join_path_checked(kept_remote, sizeof(kept_remote), selected, "keep-on-error.bin"));
  assert(!bfpilot_io_dav_text_put(endpoint, kept_remote, "retained", 8, NULL, &tag));
  assert(job_begin("delete") && remote_dav_delete_collection(endpoint, selected) == -EBUSY);
  job_end(-1, NULL);
  assert(strstr(g_job.error, "cleanup could not be confirmed"));
  assert(!join_path_checked(kept_remote, sizeof(kept_remote), g_job.destination, "keep-on-error.bin"));
  assert(!bfpilot_io_open(endpoint, kept_remote, O_RDONLY, 0, &file));
  assert(bfpilot_io_read(file, readback, 8) == 8 && !memcmp(readback, "retained", 8));
  assert(!bfpilot_io_close(file));
  assert(!bfpilot_io_rename(endpoint, g_job.destination, selected, 0));
  assert(!bfpilot_net_stat(net, "/cannot-purge/keep-on-error.bin", &st));
  bfpilot_io_end(endpoint);

  assert(!bfpilot_net_mkdir(net, "/second-profile"));
  bfpilot_net_record_t other = {.protocol = "webdav", .base = "/media/second-profile",
                                .label = "Owned destination"};
  strcpy(other.server, argv[1]);
  assert(!bfpilot_net_record_save(&other, 0));
  copy.is_move = 1;
  snprintf(copy.dst, sizeof(copy.dst), "/net/%s", other.id);
  assert(!join_path_checked(copy.src, sizeof(copy.src), root, "copy-head.bin"));
  assert(job_begin("move") && !remote_copy_run(&copy));
  job_end(0, NULL);
  assert(bfpilot_net_stat(net, "/copy-head.bin", &st) == -ENOENT);
  assert(!bfpilot_net_stat(net, "/second-profile/copy-head.bin", &st));
  assert(bfpilot_net_read(net, "/second-profile/copy-head.bin", &st, 0, readback, 9) == 9);
  assert(!memcmp(readback, "head copy", 9));

  assert(!join_path_checked(copy.src, sizeof(copy.src), root, "move-changed.bin"));
  assert(job_begin("move") && remote_copy_run(&copy) == -ESTALE);
  job_end(-1, NULL);
  assert(strstr(g_job.error, "source changed and was left alone"));
  assert(!bfpilot_net_stat(net, "/move-changed.bin", &st));
  assert(bfpilot_net_read(net, "/move-changed.bin", &st, 0, readback, 6) == 6);
  assert(!memcmp(readback, "after!", 6));
  assert(!bfpilot_net_stat(net, "/second-profile/move-changed.bin", &st));
  assert(bfpilot_net_read(net, "/second-profile/move-changed.bin", &st, 0, readback, 6) == 6);
  assert(!memcmp(readback, "before", 6));
  assert(job_begin("move") && remote_copy_run(&copy) == -EEXIST);
  job_end(-1, NULL);

  assert(!join_path_checked(copy.src, sizeof(copy.src), root, "move-weak.bin"));
  assert(job_begin("move") && remote_copy_run(&copy) == -ENOTSUP);
  job_end(-1, NULL);
  assert(strstr(g_job.error, "strong WebDAV source revision"));
  assert(!bfpilot_net_stat(net, "/move-weak.bin", &st));
  assert(bfpilot_net_stat(net, "/second-profile/move-weak.bin", &st) == -ENOENT);

  assert(!join_path_checked(copy.src, sizeof(copy.src), root, "move-unconfirmed.bin"));
  assert(job_begin("move") && remote_copy_run(&copy) == -EIO);
  job_end(-1, NULL);
  assert(strstr(g_job.error, "publication could not be confirmed"));
  assert(!bfpilot_net_stat(net, "/move-unconfirmed.bin", &st));
  assert(!bfpilot_net_stat(net, "/second-profile/move-unconfirmed.bin", &st));
  assert(bfpilot_net_read(net, "/second-profile/move-unconfirmed.bin", &st, 0, readback, 7) == 7);
  assert(!memcmp(readback, "unknown", 7));
  assert(!bfpilot_net_record_remove(other.id));

  char local_move_root[] = "/tmp/bfpilot-move-local-XXXXXX";
  assert(mkdtemp(local_move_root));
  snprintf(copy.dst, sizeof(copy.dst), "%s", local_move_root);
  const struct {
    const char *name, *expected;
    int rc;
  } local_moves[] = {
    {"move-local-ok.bin", "moved local", 0},
    {"move-local-fallback.bin", "moved without a link", 0},
    {"move-local-changed.bin", "before", -ESTALE},
    {"move-local-conflict.bin", "other client", -EEXIST},
    {"move-local-sync.bin", "retain source", -EIO},
  };
  write_fixture(local_move_root, local_moves[3].name, "other client", 12);
  for (size_t i = 0; i < sizeof(local_moves) / sizeof(local_moves[0]); ++i) {
    const char *name = local_moves[i].name;
    char relative[96], output[1024];
    snprintf(relative, sizeof(relative), "/%s", name);
    assert(!join_path_checked(copy.src, sizeof(copy.src), root, name));
    assert(!join_path_checked(output, sizeof(output), local_move_root, name));
    fail_directory_sync = local_moves[i].rc == -EIO;
    no_hardlink = !strcmp(name, "move-local-fallback.bin");
    assert(job_begin("move") && remote_copy_run(&copy) == local_moves[i].rc);
    fail_directory_sync = 0;
    no_hardlink = 0;
    job_end(local_moves[i].rc, NULL);
    if (local_moves[i].rc == -EIO)
      assert(!strcmp(g_job.error, "Could not confirm the local destination. The source was left in place."));
    assert(bfpilot_net_stat(net, relative, &st) == (local_moves[i].rc ? 0 : -ENOENT));
    FILE *published = fopen(output, "rb");
    size_t expect = strlen(local_moves[i].expected);
    assert(published && fread(readback, 1, sizeof(readback), published) == expect && !fclose(published));
    assert(!memcmp(readback, local_moves[i].expected, expect));
    assert(!unlink(output));
  }
  assert(!join_path_checked(copy.src, sizeof(copy.src), root, "move-local-get.bin"));
  assert(!join_path_checked(selected, sizeof(selected), local_move_root, "move-local-get.bin"));
  assert(job_begin("move") && remote_copy_run(&copy) == -ESTALE);
  job_end(-1, NULL);
  assert(lstat(selected, &st) < 0 && errno == ENOENT);
  assert(!bfpilot_net_stat(net, "/move-local-get.bin", &st));
  assert(!rmdir(local_move_root));
  puts("PASS WebDAV local move conflict, source mutation, failed directory sync and exact local bytes");

  assert(!bfpilot_io_endpoint(root, &endpoint));
  check_replace(&request, root, endpoint, "replace-ok.bin", 256, 200, "incoming");
  check_replace(&request, root, endpoint, "replace-stale.bin", 257, 409, "new456");
  check_replace(&request, root, endpoint, "replace-restore.bin", 258, 507, "old123");
  check_replace(&request, root, endpoint, "replace-unsupported.bin", 261, 409, "old123");
  stages = 0;
  assert(!bfpilot_net_list(net, "/", count_previous, &stages) && !stages);
  check_replace(&request, root, endpoint, "replace-race.bin", 259, 502, "concurrent");
  check_replace(&request, root, endpoint, "replace-lost.bin", 260, 502, "incoming");
  assert(!bfpilot_net_list(net, "/", count_previous, &stages) && stages == 2);

  char copy_root[] = "/tmp/bfpilot-copy-replace-XXXXXX";
  assert(mkdtemp(copy_root));
  write_fixture(copy_root, "replace-copy.bin", "new copy", 8);
  assert(!join_path_checked(copy.src, sizeof(copy.src), copy_root, "replace-copy.bin"));
  snprintf(copy.dst, sizeof(copy.dst), "%s", root);
  assert(!join_path_checked(selected, sizeof(selected), root, "replace-copy.bin"));
  assert(!bfpilot_io_dav_file_version(endpoint, selected, copy.revision, tag.etag));
  copy.is_move = 1;
  copy.overwrite = 1;
  assert(job_begin("move") && !remote_copy_run(&copy));
  job_end(0, NULL);
  check_file(endpoint, selected, "new copy");
  assert(lstat(copy.src, &st) < 0 && errno == ENOENT);
  assert(!rmdir(copy_root));
  bfpilot_io_end(endpoint);
  bfpilot_net_close(net);
  assert(!bfpilot_net_record_remove(record.id));
  assert(!atomic_load(&g_job.busy));
  puts("PASS WebDAV upload controls and file/folder copy/move, exact bytes, source preservation and stage cleanup");
  return 0;
}
