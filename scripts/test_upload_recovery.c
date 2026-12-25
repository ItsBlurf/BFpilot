/* POSIX upload recovery controls. Build with -ffunction-sections
 * -fdata-sections, src/fs_at.c, src/path_ops.c, src/url_codec.c and
 * -Wl,--gc-sections,--wrap=fsync,--wrap=recv,--wrap=write,--wrap=unlink -pthread.
 * SMB controls supply deterministic responses at the VFS boundary. */
#include <assert.h>
#include <signal.h>
#include <sys/wait.h>
static char test_receipt_directory[256];
#define BFPILOT_UPLOAD_RECEIPT_DIR test_receipt_directory
#include "../src/transfer.c"
__attribute__((weak)) void bfpilot_notify_job(const char *title, const char *detail, long elapsed_ms) { (void)title; (void)detail; (void)elapsed_ms; }

static char directory[] = "/tmp/bfpilot-upload-recovery-XXXXXX";
static char final_path[256], staging_path[256], response[4096];
static const char *remote_root = "/smb/fixture";
static int lose_reply, lose_smb_rename, fail_sync, recv_timeout;
static int fail_stage_write;
static int fail_stage_unlink;
static int fail_receipt_file_after;
static int response_status, keep_alive;
static char upload_log[1100];

static void remote_path(const char *path, char *out, size_t size) {
  assert(!strncmp(path, remote_root, strlen(remote_root)));
  int n = snprintf(out, size, "%s%s", directory, path + strlen(remote_root));
  assert(n > 0 && (size_t)n < size);
}

int bfpilot_smb_path(const char *path) { return !strncmp(path, "/smb/", 5); }
int bfpilot_io_network_path(const char *path) { (void)path; return 0; }
int bfpilot_io_virtual_path(const char *path) { return bfpilot_smb_path(path); }
void bfpilot_log(const char *fmt, ...) {
  if(strncmp(fmt, "upload end ", 11)) return;
  va_list args;
  va_start(args, fmt);
  vsnprintf(upload_log, sizeof(upload_log), fmt, args);
  va_end(args);
}
void bfpilot_fs_get_download_stats(bfpilot_download_stats_t *out) { memset(out, 0, sizeof(*out)); }
void bfpilot_search_mark_stale(const char *reason) { (void)reason; }
void websrv_conn_set_keep_alive(int on) { keep_alive = on; }

int websrv_get_query_arg(const http_request_t *req, const char *key,
                         char *out, size_t size) {
  return bfpilot_form_arg(req->query, key, out, size);
}

int websrv_send(int fd, int status, const char *mime, const void *data, size_t size) {
  (void)fd;
  assert(!strcmp(mime, "application/json") && size < sizeof(response));
  response_status = status;
  if(lose_reply) { errno = EPIPE; return -1; }
  memcpy(response, data, size);
  response[size] = '\0';
  return 0;
}

int bfpilot_drive_missing(const char *path) { (void)path; return 0; }
int bfpilot_stage_path(const char *dir, const char *kind, char *out, size_t size) {
  assert(!strcmp(dir, directory) && !strcmp(kind, "upload"));
  int n = snprintf(out, size, "%s/upload-stage", dir);
  assert(n > 0 && (size_t)n < size && (size_t)n < sizeof(staging_path));
  memcpy(staging_path, out, (size_t)n + 1);
  return 0;
}

int bfpilot_stage_path_avoiding(const char *dir, const char *kind, const char *avoid,
                               char *out, size_t size) {
  (void)dir; (void)kind; (void)avoid; (void)out; (void)size;
  abort();
}

struct bfpilot_io { int remote; };
struct bfpilot_io_file { int fd; };

int bfpilot_io_endpoint(const char *path, bfpilot_io_t **out) {
  static bfpilot_io_t endpoint = {.remote = 1};
  assert(bfpilot_smb_path(path));
  *out = &endpoint;
  return 0;
}
int bfpilot_io_remote(const bfpilot_io_t *endpoint) { return endpoint->remote; }
const char *bfpilot_io_root(const bfpilot_io_t *endpoint) {
  assert(endpoint->remote);
  return remote_root;
}
void bfpilot_io_end(bfpilot_io_t *endpoint) { assert(endpoint->remote); }
int bfpilot_io_space(bfpilot_io_t *endpoint, const char *path, bfpilot_io_space_t *out) {
  (void)endpoint; (void)path; (void)out;
  return -ENOTSUP;
}
int bfpilot_io_mkdirs(bfpilot_io_t *endpoint, const char *path, mode_t mode) {
  char local[256];
  assert(endpoint->remote);
  remote_path(path, local, sizeof(local));
  return mkdir(local, mode) == 0 || errno == EEXIST ? 0 : -errno;
}
int bfpilot_io_lstat(bfpilot_io_t *endpoint, const char *path, struct stat *st) {
  char local[256];
  assert(endpoint->remote);
  remote_path(path, local, sizeof(local));
  return lstat(local, st) == 0 ? 0 : -errno;
}
int bfpilot_io_open(bfpilot_io_t *endpoint, const char *path, int flags, mode_t mode,
                    bfpilot_io_file_t **out) {
  static bfpilot_io_file_t file;
  assert(endpoint->remote);
  remote_path(path, staging_path, sizeof(staging_path));
  file.fd = open(staging_path, flags, mode);
  if(file.fd < 0) return -errno;
  *out = &file;
  return 0;
}
ssize_t bfpilot_io_write(bfpilot_io_file_t *file, const void *data, size_t size) {
  ssize_t n = write(file->fd, data, size);
  return n < 0 ? -errno : n;
}
void bfpilot_io_write_behind(bfpilot_io_file_t *file) { (void)file; }
int bfpilot_io_sync(bfpilot_io_file_t *file) { return fsync(file->fd) == 0 ? 0 : -errno; }
int bfpilot_io_close(bfpilot_io_file_t *file) { return close(file->fd) == 0 ? 0 : -errno; }
int bfpilot_io_rename(bfpilot_io_t *endpoint, const char *source, const char *dest, int replace) {
  char from[256], to[256];
  (void)replace;
  assert(endpoint->remote);
  remote_path(source, from, sizeof(from));
  remote_path(dest, to, sizeof(to));
  if(rename(from, to) != 0) return -errno;
  return lose_smb_rename ? -ETIMEDOUT : 0;
}
int bfpilot_io_remove(bfpilot_io_t *endpoint, const char *path, int is_dir) {
  char local[256];
  assert(endpoint->remote && !is_dir);
  remote_path(path, local, sizeof(local));
  return unlink(local) == 0 ? 0 : -errno;
}

int __real_fsync(int fd);
int __wrap_fsync(int fd) {
  char descriptor[48], path[1024];
  snprintf(descriptor, sizeof(descriptor), "/proc/self/fd/%d", fd);
  ssize_t length = readlink(descriptor, path, sizeof(path) - 1);
  if(length >= 0) {
    path[length] = 0;
    size_t directory_length = strlen(test_receipt_directory);
    if(!strncmp(path, test_receipt_directory, directory_length) &&
       (!path[directory_length] || path[directory_length] == '/')) {
      if(path[directory_length] && fail_receipt_file_after > 0 &&
         !--fail_receipt_file_after) { errno = EIO; return -1; }
      return __real_fsync(fd);
    }
  }
  if(fail_sync) { errno = EIO; return -1; }
  return __real_fsync(fd);
}
ssize_t __real_recv(int fd, void *buf, size_t size, int flags);
ssize_t __wrap_recv(int fd, void *buf, size_t size, int flags) {
  if(recv_timeout) {
    const struct timespec wait = {0, 25 * 1000 * 1000};
    nanosleep(&wait, NULL);
    errno = EAGAIN;
    return -1;
  }
  return __real_recv(fd, buf, size, flags);
}

ssize_t __real_write(int fd, const void *buf, size_t size);
ssize_t __wrap_write(int fd, const void *buf, size_t size) {
  if(fail_stage_write) {
    char descriptor[48], path[1024];
    snprintf(descriptor, sizeof(descriptor), "/proc/self/fd/%d", fd);
    ssize_t length = readlink(descriptor, path, sizeof(path) - 1);
    if(length >= 0) {
      path[length] = '\0';
      if(!strcmp(path, staging_path)) { errno = ENOSPC; return -1; }
    }
  }
  return __real_write(fd, buf, size);
}

int __real_unlink(const char *path);
int __wrap_unlink(const char *path) {
  if(fail_stage_unlink && !strcmp(path, staging_path)) {
    errno = EACCES;
    return -1;
  }
  return __real_unlink(path);
}

static void request_id(unsigned number, char *id, size_t size) {
  assert(snprintf(id, size, "%032x", number) == UPLOAD_ID_LENGTH);
}

static int run_upload(unsigned number, int remote, int fd, const void *data,
                      size_t initial_size, size_t size) {
  char id[UPLOAD_ID_LENGTH + 1];
  request_id(number, id, sizeof(id));
  http_request_t req = {.fd = fd};
  snprintf(req.query, sizeof(req.query), "path=%s&filename=sample.bin&overwrite=1&uploadId=%s",
           remote ? remote_root : directory, id);
  keep_alive = 1;
  return transfer_upload_request(&req, data, initial_size, size);
}

static void expect_receipt(unsigned number, const char *state) {
  char id[UPLOAD_ID_LENGTH + 1], expected[60];
  request_id(number, id, sizeof(id));
  http_request_t req = {.fd = -1};
  snprintf(req.query, sizeof(req.query), "uploadId=%s", id);
  snprintf(expected, sizeof(expected), "\"state\":\"%s\"", state);
  assert(upload_status_request(&req) == 0 && response_status == 200);
  assert(strstr(response, id) && strstr(response, expected));
}

static void expect_receipt_after_restart(const char *program, unsigned number, const char *state,
                                         const char *path) {
  char id[40];
  snprintf(id, sizeof(id), "%u", number);
  pid_t child = fork();
  assert(child >= 0);
  if(!child) {
    execl(program, program, test_receipt_directory, id, state, path, (char *)NULL);
    _exit(127);
  }
  int result;
  assert(waitpid(child, &result, 0) == child && WIFEXITED(result) && !WEXITSTATUS(result));
}

static void verify_file(const unsigned char *data, size_t size) {
  unsigned char buffer[32768];
  FILE *file = fopen(final_path, "rb");
  assert(file);
  for(size_t offset = 0; offset < size;) {
    size_t amount = size - offset < sizeof(buffer) ? size - offset : sizeof(buffer);
    assert(fread(buffer, 1, amount, file) == amount && !memcmp(buffer, data + offset, amount));
    offset += amount;
  }
  assert(fgetc(file) == EOF && fclose(file) == 0);
  assert(access(staging_path, F_OK) != 0 && errno == ENOENT);
  assert(!atomic_load(&g_job.busy));
}

struct upload_body {
  int fd;
  const unsigned char *data;
  size_t size;
};

static void *send_body(void *context) {
  struct upload_body *body = context;
  assert(write_all_fd(body->fd, body->data, body->size) == 0);
  assert(shutdown(body->fd, SHUT_WR) == 0);
  return NULL;
}

int main(int argc, char **argv) {
  if(argc == 5) {
    assert(strlen(argv[1]) < sizeof(test_receipt_directory));
    strcpy(test_receipt_directory, argv[1]);
    unsigned number = (unsigned)strtoul(argv[2], NULL, 10);
    expect_receipt(number, argv[3]);
    assert(strstr(response, argv[4]));
    char id[UPLOAD_ID_LENGTH + 1];
    request_id(number, id, sizeof(id));
    assert(upload_receipt_begin(id, 9, argv[4]) == -EEXIST);
    return 0;
  }
  assert(argc == 1);
  assert(mkdtemp(directory));
  snprintf(test_receipt_directory, sizeof(test_receipt_directory), "%s/receipts", directory);
  snprintf(final_path, sizeof(final_path), "%s/sample.bin", directory);
  /* Reproduce a recursive chmod on BFpilot's own state before startup. */
  assert(!mkdir(test_receipt_directory, 0700));
  char original[320], holder[320], retained_dir[380], record[420];
  snprintf(original, sizeof(original), "%s/slot-000.receipt", test_receipt_directory);
  int marker = open(original, O_CREAT | O_EXCL | O_WRONLY, 0600);
  assert(marker >= 0 && write(marker, "old", 3) == 3 && !close(marker));
  assert(!chmod(original, 0777) && !chmod(test_receipt_directory, 0777));
  expect_receipt(1, "unknown");
  struct stat store;
  assert(!lstat(test_receipt_directory, &store) && (store.st_mode & 0777) == 0700);
  snprintf(holder, sizeof(holder), "%s/receipts-held-%ld-0", directory, (long)getpid());
  assert(!lstat(holder, &store) && (store.st_mode & 0777) == 0700);
  snprintf(retained_dir, sizeof(retained_dir), "%s/receipts", holder);
  snprintf(record, sizeof(record), "%s/slot-000.receipt", retained_dir);
  marker = open(record, O_RDONLY | O_NOFOLLOW);
  char bytes[4] = {0};
  assert(marker >= 0 && read(marker, bytes, sizeof(bytes)) == 3 && !strcmp(bytes, "old"));
  assert(!close(marker) && !unlink(record) && !rmdir(retained_dir) && !rmdir(holder));
  puts("PASS exposed receipts preserved separately, no old success reported");
  const size_t size = 32U * 1024U * 1024U;
  const size_t large_size = 2 * size;
  unsigned char *data = malloc(large_size);
  assert(data);
  for(size_t i = 0; i < large_size; i++) data[i] = (unsigned char)(i * 17U + 33U);

  lose_reply = 1;
  assert(run_upload(1, 0, -1, data, size, size) == -1 && response_status == 200);
  lose_reply = 0;
  expect_receipt(1, "complete");
  assert(!strstr(response, staging_path));
  verify_file(data, size);
  assert(run_upload(1, 0, -1, "bad", 3, 3) == 0 && response_status == 409 && !keep_alive);
  verify_file(data, size);
  puts("PASS committed local 32 MiB survives lost HTTP reply; duplicate ID cannot replay");

  int pair[2];
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
  assert(shutdown(pair[1], SHUT_WR) == 0);
  lose_reply = 1;
  assert(run_upload(2, 0, pair[0], "bad", 3, size) == -1 && !keep_alive);
  lose_reply = 0;
  close(pair[0]); close(pair[1]);
  expect_receipt(2, "failed");
  verify_file(data, size);
  puts("PASS pre-publication body disconnect reports failure and preserves the old bytes");

  recv_timeout = 1;
  assert(run_upload(3, 0, -1, "bad", 3, size) == 0 && !keep_alive);
  recv_timeout = 0;
  expect_receipt(3, "failed");
  assert(strstr(response, strerror(ETIMEDOUT)) && !strstr(response, staging_path));
  assert(g_upload.recv_ms >= 20 && g_upload.error_code == ETIMEDOUT);
  assert(atomic_load(&g_job.last_errno) == ETIMEDOUT);
  verify_file(data, size);
  puts("PASS idle local receive timeout releases the slot and removes the stage");

  recv_timeout = fail_stage_unlink = 1;
  assert(!run_upload(303, 0, -1, "bad", 3, size) && response_status == 500);
  recv_timeout = fail_stage_unlink = 0;
  expect_receipt(303, "failed");
  assert(strstr(response, staging_path) && strstr(response, strerror(EACCES)));
  assert(atomic_load(&g_job.last_errno) == ETIMEDOUT);
  expect_receipt_after_restart(argv[0], 303, "failed", staging_path);
  FILE *retained = fopen(staging_path, "rb");
  char partial_bytes[4];
  assert(retained && fread(partial_bytes, 1, sizeof(partial_bytes), retained) == 3);
  assert(!memcmp(partial_bytes, "bad", 3) && !fclose(retained));
  assert(!unlink(staging_path));
  verify_file(data, size);
  puts("PASS failed stage cleanup reports the retained file across restart");

  fail_stage_write = 1;
  assert(run_upload(302, 0, -1, "bad", 3, 3) == 0 && response_status == 507);
  fail_stage_write = 0;
  expect_receipt(302, "failed");
  assert(g_upload.bytes_received == 3 && g_upload.declared_bytes == 3 && g_upload.bytes == 0);
  assert(g_upload.error_code == ENOSPC && strstr(upload_log, "declared=3 bytes_read=3 bytes_written=0"));
  assert(atomic_load(&g_job.last_errno) == ENOSPC);
  char diagnostic_id[UPLOAD_ID_LENGTH + 1];
  request_id(302, diagnostic_id, sizeof(diagnostic_id));
  http_request_t diag_request = {.fd = -1};
  assert(!transfer_stats_handler(&diag_request) && response_status == 200);
  assert(strstr(response, diagnostic_id) && strstr(upload_log, diagnostic_id) &&
         strstr(response, "\"bytes\":0,\"receivedBytes\":3,\"declaredBytes\":3"));
  verify_file(data, size);
  puts("PASS upload diagnostics correlate a failed write with its receipt and distinct byte counts");

  fail_sync = 1;
  assert(run_upload(4, 0, -1, "bad", 3, 3) == 0 && response_status == 500);
  fail_sync = 0;
  expect_receipt(4, "failed");
  verify_file(data, size);
  puts("PASS sync failure leaves the previous file intact with a failed receipt");

  lose_reply = 1;
  assert(run_upload(5, 1, -1, data, size, size) == -1 && response_status == 200);
  lose_reply = 0;
  expect_receipt(5, "complete");
  verify_file(data, size);
  lose_smb_rename = 1;
  data[0] ^= 0xff;
  assert(run_upload(6, 1, -1, data, size, size) == 0 && response_status == 502);
  lose_smb_rename = 0;
  expect_receipt(6, "unconfirmed");
  verify_file(data, size);
  puts("PASS modeled SMB distinguishes lost HTTP reply from unacknowledged rename");

  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
  struct upload_body body = {.fd = pair[1], .data = data, .size = large_size};
  pthread_t writer;
  assert(pthread_create(&writer, NULL, send_body, &body) == 0);
  lose_reply = 1;
  assert(run_upload(7, 0, pair[0], NULL, 0, large_size) == -1 && response_status == 200);
  lose_reply = 0;
  assert(pthread_join(writer, NULL) == 0);
  close(pair[0]); close(pair[1]);
  expect_receipt(7, "complete");
  verify_file(data, large_size);
  puts("PASS next upload streams 64 MiB through a socket and recovers the lost reply");
  expect_receipt_after_restart(argv[0], 7, "complete", final_path);
  expect_receipt_after_restart(argv[0], 6, "unconfirmed", "/smb/fixture/sample.bin");
  expect_receipt_after_restart(argv[0], 2, "failed", final_path);
  fail_receipt_file_after = 1;
  assert(!run_upload(300, 0, -1, data, size, size) && response_status == 503);
  verify_file(data, large_size);
  fail_receipt_file_after = 2;
  assert(!run_upload(304, 0, -1, data, size, size) && response_status == 503 && !keep_alive);
  expect_receipt(304, "failed");
  assert(strstr(response, "temporary path could not be recorded") && !strstr(response, staging_path));
  expect_receipt_after_restart(argv[0], 304, "failed", final_path);
  verify_file(data, large_size);
  fail_receipt_file_after = 3;
  assert(!run_upload(301, 0, -1, data, size, size) && response_status == 502);
  expect_receipt(301, "unconfirmed");
  expect_receipt_after_restart(argv[0], 301, "unconfirmed", final_path);
  verify_file(data, size);
  assert(!run_upload(301, 0, -1, data, size, size) && response_status == 409);
  puts("PASS durable terminal results, receipt admission failure, and ambiguous publication on receipt write failure");

  expect_receipt(1, "complete");
  char id[UPLOAD_ID_LENGTH + 1];
  request_id(8, id, sizeof(id));
  assert(upload_receipt_begin(id, 9, final_path) == 0);
  assert(!upload_receipt_update(id, UPLOAD_PENDING, NULL, "/net/test/owned-previous.bin"));
  expect_receipt_after_restart(argv[0], 8, "unconfirmed", "owned-previous.bin");
  for(unsigned i = 9; i < 9 + 2 * UPLOAD_RECEIPT_LIMIT; i++) {
    request_id(i, id, sizeof(id));
    assert(upload_receipt_begin(id, 3, final_path) == 0);
    assert(!upload_receipt_finish(id, UPLOAD_COMPLETE, NULL));
  }
  expect_receipt(8, "pending");
  expect_receipt(1, "unknown");
  expect_receipt_after_restart(argv[0], 8, "unconfirmed", "owned-previous.bin");
  puts("PASS bounded receipt history never evicts a pending operation");

  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
  pid_t interrupted = fork();
  assert(interrupted >= 0);
  if(!interrupted) {
    close(pair[1]);
    _exit(run_upload(400, 0, pair[0], data, 128, size) ? 1 : 0);
  }
  close(pair[0]);
  struct stat partial;
  int observed = 0;
  for(unsigned attempt = 0; attempt < 300; ++attempt) {
    if(!stat(staging_path, &partial) && partial.st_size == 128) {
      observed = 1;
      break;
    }
    const struct timespec delay = {0, 10 * 1000 * 1000};
    nanosleep(&delay, NULL);
  }
  assert(!kill(interrupted, SIGKILL));
  int status;
  assert(waitpid(interrupted, &status, 0) == interrupted && WIFSIGNALED(status));
  close(pair[1]);
  assert(observed);
  expect_receipt_after_restart(argv[0], 400, "unconfirmed", staging_path);
  assert(!unlink(staging_path));
  verify_file(data, size);
  puts("PASS a terminated upload process leaves its partial stage and a non-replayable unconfirmed receipt");

  free(data);
  char remote_stage_dir[256];
  snprintf(remote_stage_dir, sizeof(remote_stage_dir), "%s/.bfpilot-staging", directory);
  for(size_t i = 0; i < UPLOAD_RECEIPT_LIMIT; ++i) {
    char name[24];
    snprintf(name, sizeof(name), "slot-%03zu.receipt", i);
    assert(!bfpilot_fs_unlinkat(upload_receipts_directory, name, 0));
  }
  assert(!close(upload_receipts_directory) && !rmdir(test_receipt_directory));
  assert(unlink(final_path) == 0 && rmdir(remote_stage_dir) == 0 && rmdir(directory) == 0);
}
