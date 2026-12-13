/* Run against an owned FTP fixture serving /media with one existing.bin. */
#include <assert.h>
#include "../src/transfer.c"
__attribute__((weak)) void bfpilot_notify_job(const char *title, const char *detail, long elapsed_ms) { (void)title; (void)detail; (void)elapsed_ms; }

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

static int publish(const char *query, const char *data, size_t size, int fd) {
  http_request_t request = {.fd = fd};
  snprintf(request.query, sizeof(request.query), "%s", query);
  return transfer_upload_request(&request, data, size, 32768);
}

static void get_receipt(const char *id, const char *state) {
  http_request_t request = {.fd = -1};
  snprintf(request.query, sizeof(request.query), "uploadId=%s", id);
  assert(!upload_status_request(&request));
  char expected[80];
  snprintf(expected, sizeof(expected), "\"state\":\"%s\"", state);
  assert(response_status == 200 && strstr(response, expected));
}

int main(int argc, char **argv) {
  assert(argc == 4 && strlen(argv[1]) < sizeof(((bfpilot_net_record_t *)0)->server));
  bfpilot_net_record_t record = {.protocol = "ftp", .base = "/media", .label = "Owned fixture"};
  snprintf(record.user, sizeof(record.user), "%s", argv[2]);
  snprintf(record.password, sizeof(record.password), "%s", argv[3]);
  strcpy(record.server, argv[1]);
  assert(!bfpilot_net_record_save(&record, 0));
  char query[256], data[32768], readback[32768];
  for(size_t i = 0; i < sizeof(data); ++i) data[i] = (char)i;
  const char id[] = "72345678901234567890000000000001";
  snprintf(query, sizeof(query), "path=/net/%s&filename=existing.bin&unique=1&uploadId=%s", record.id, id);
  drop_response = 1;
  assert(publish(query, data, sizeof(data), -1) == -1);
  assert(response_status == 200);
  drop_response = 0;
  get_receipt(id, "complete");
  const char *path = strstr(response, "\"path\":\"");
  assert(path);
  path += strlen("\"path\":\"");
  char final[1024];
  size_t length = strcspn(path, "\"");
  assert(length && length < sizeof(final));
  memcpy(final, path, length);
  final[length] = 0;
  assert(strstr(final, "/BFpilot-upload-"));
  assert(strcmp(path_basename(final), "existing.bin"));
  bfpilot_io_t *endpoint = NULL;
  bfpilot_io_file_t *file = NULL;
  assert(!bfpilot_io_endpoint(final, &endpoint));
  assert(!bfpilot_io_open(endpoint, final, O_RDONLY, 0, &file));
  assert(bfpilot_io_read(file, readback, sizeof(readback)) == sizeof(readback));
  assert(!memcmp(data, readback, sizeof(readback)));
  assert(!bfpilot_io_close(file));
  bfpilot_io_end(endpoint);

  snprintf(query, sizeof(query), "path=/net/%s&filename=existing.bin", record.id);
  assert(!publish(query, data, sizeof(data), -1) && response_status == 409);
  snprintf(query, sizeof(query), "path=/net/%s&filename=existing.bin&unique=1&relpath=escape", record.id);
  assert(!publish(query, data, sizeof(data), -1) && response_status == 400);
  int pair[2];
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
  assert(!shutdown(pair[1], SHUT_WR));
  const char interrupted[] = "72345678901234567890000000000002";
  snprintf(query, sizeof(query), "path=/net/%s&filename=existing.bin&unique=1&uploadId=%s",
           record.id, interrupted);
  assert(!publish(query, data, 300, pair[0]) && response_status == 500);
  get_receipt(interrupted, "failed");
  assert(!strstr(response, "\"path\""));
  close(pair[0]);
  close(pair[1]);

  const char named_id[] = "72345678901234567890000000000003";
  snprintf(query, sizeof(query), "path=/net/%s&filename=named.bin&relpath=child&ftpPublish=1&uploadId=%s",
           record.id, named_id);
  drop_response = 1;
  assert(publish(query, data, sizeof(data), -1) == -1 && response_status == 200);
  drop_response = 0;
  get_receipt(named_id, "complete");
  assert(strstr(response, "/child/named.bin"));
  assert(!publish(query, data, sizeof(data), -1) && response_status == 409);
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
  assert(!shutdown(pair[1], SHUT_WR));
  const char short_id[] = "72345678901234567890000000000004";
  snprintf(query, sizeof(query), "path=/net/%s&filename=existing.bin&ftpPublish=1&uploadId=%s",
           record.id, short_id);
  assert(!publish(query, data, 300, pair[0]) && response_status == 500);
  get_receipt(short_id, "failed");
  close(pair[0]);
  close(pair[1]);
  const char declined_id[] = "72345678901234567890000000000005";
  snprintf(query, sizeof(query), "path=/net/%s&filename=existing.bin&ftpPublish=1&uploadId=%s",
           record.id, declined_id);
  assert(!publish(query, data, sizeof(data), -1) && response_status == 409);
  get_receipt(declined_id, "failed");
  puts("FTP unique and approved named upload receipts, duplicate protection, nested file, and short upload recovery passed.");
  return 0;
}
