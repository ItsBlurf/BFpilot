/* Exercise the FTP rename action with a fixture-owned connection. */
#include <assert.h>
#include "../src/transfer.c"
__attribute__((weak)) void bfpilot_notify_job(const char *title, const char *detail, long elapsed_ms) { (void)title; (void)detail; (void)elapsed_ms; }

static int response_status;
void bfpilot_log(const char *format, ...) { (void)format; }
void bfpilot_search_mark_stale(const char *reason) { (void)reason; }

int websrv_send(int fd, int status, const char *mime, const void *data, size_t size) {
  (void)fd;
  assert(!strcmp(mime, "application/json"));
  response_status = status;
  printf("%d %.*s\n", status, (int)size, (const char *)data);
  return 0;
}

int websrv_send_text(int fd, int status, const char *mime, const char *body) {
  return websrv_send(fd, status, mime, body, strlen(body));
}

int main(int argc, char **argv) {
  assert(argc == 9);
  bfpilot_net_record_t record = {.label = "Owned test fixture"};
  snprintf(record.protocol, sizeof(record.protocol), "%s", argv[1]);
  snprintf(record.server, sizeof(record.server), "%s", argv[2]);
  snprintf(record.base, sizeof(record.base), "%s", argv[3]);
  snprintf(record.user, sizeof(record.user), "%s", argv[4]);
  snprintf(record.password, sizeof(record.password), "%s", argv[5]);
  assert(!bfpilot_net_record_save(&record, 0));

  char form[4096];
  int n = snprintf(form, sizeof(form), "src=/net/%s/%s&dst=/net/%s/%s%s",
                   record.id, argv[6], record.id, argv[7], argv[8]);
  assert(n > 0 && (size_t)n < sizeof(form));
  http_request_t request = {.fd = -1};
  assert(!ftp_rename_request(&request, form));
  assert(response_status >= 200);
  assert(!bfpilot_net_record_remove(record.id));
  bfpilot_net_record_clear(&record);
  return 0;
}
