/* Run against an owned WebDAV fixture, with BFPILOT_NET_DIR set to a scratch path. */
#include <assert.h>
#include "../src/transfer.c"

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
  assert(upload_receipt_begin(id, length) == 0);
  drop_response = 1;
  assert(remote_upload_request(&request, id, root, destination,
                               (const char *)payload, length, length) == -1);
  assert(response_status == 200);
  drop_response = 0;
  check_receipt(id, "complete");

  assert(upload_receipt_begin(duplicate, 7) == 0);
  assert(remote_upload_request(&request, duplicate, root, destination, "replace", 7, 7) == 0);
  assert(response_status == 409);
  check_receipt(duplicate, "failed");

  int sockets[2];
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
  assert(!shutdown(sockets[1], SHUT_WR));
  request.fd = sockets[0];
  assert(upload_receipt_begin(interrupted, length) == 0);
  assert(remote_upload_request(&request, interrupted, root, cancelled, "partial", 7, length) == 0);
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

  bfpilot_net_t *net = NULL;
  bfpilot_net_config_t config;
  assert(!bfpilot_net_record_config(&record, &config) && !bfpilot_net_open(&config, &net));
  int stages = 0;
  assert(!bfpilot_net_list(net, "/.bfpilot-staging", count_child, &stages) && !stages);
  bfpilot_net_close(net);
  assert(!bfpilot_net_record_remove(record.id));
  assert(!atomic_load(&g_job.busy));
  puts("PASS real WebDAV upload, lost HTTP reply receipt, no-clobber, disconnect, exact bytes and stage cleanup");
  return 0;
}
