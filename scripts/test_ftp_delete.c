/* Exercise the file-manager delete admission and worker against a fixture FTP server. */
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

int main(int argc, char **argv) {
  assert(argc == 8);
  bfpilot_net_record_t record = {.protocol = "ftp", .label = "Owned test fixture"};
  snprintf(record.server, sizeof(record.server), "%s", argv[1]);
  snprintf(record.base, sizeof(record.base), "%s", argv[2]);
  snprintf(record.user, sizeof(record.user), "%s", argv[3]);
  snprintf(record.password, sizeof(record.password), "%s", argv[4]);
  assert(!bfpilot_net_record_save(&record, 0));

  char path[1024];
  int n = snprintf(path, sizeof(path), "/net/%s%s", record.id, argv[5]);
  assert(n > 0 && (size_t)n < sizeof(path));
  http_request_t request = {.fd = -1};
  assert(!delete_handler_values(&request, path, atoi(argv[6]), ""));
  assert(response_status > 0);
  if (response_status == 200) {
    for (unsigned i = 0; i < 2000 && atomic_load(&g_job.busy); i++) {
      if (!strcmp(argv[7], "cancel")) {
        pthread_mutex_lock(&g_job.lock);
        int removing = strstr(g_job.current, "/a.bin") != NULL && atomic_load(&g_job.total_known);
        pthread_mutex_unlock(&g_job.lock);
        if (removing) atomic_store(&g_job.cancel, 1);
      }
      usleep(5000);
    }
    assert(!atomic_load(&g_job.busy));
    printf("%d %d %s\n", atomic_load(&g_job.last_errno),
           atomic_load(&g_job.done_files), g_job.error);
  }
  assert(!bfpilot_net_record_remove(record.id));
  bfpilot_net_record_clear(&record);
  return 0;
}
