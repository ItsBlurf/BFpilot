/* Exercise ordinary editor requests against an owned FTP fixture. */
#include <assert.h>
#include "../src/transfer.c"
__attribute__((weak)) void bfpilot_notify_job(const char *title, const char *detail, long elapsed_ms) { (void)title; (void)detail; (void)elapsed_ms; }

static int response_status;
static char response[4096];
void bfpilot_log(const char *format, ...) { (void)format; }
void bfpilot_search_mark_stale(const char *reason) { (void)reason; }

int websrv_get_query_arg(const http_request_t *req, const char *name,
                         char *out, size_t capacity) {
  return bfpilot_form_arg(req->query, name, out, capacity);
}

int websrv_send(int fd, int status, const char *mime, const void *data, size_t size) {
  (void)fd;
  assert(!strcmp(mime, "application/json") && size < sizeof(response));
  response_status = status;
  memcpy(response, data, size);
  response[size] = 0;
  return 0;
}

static void extract_version(char version[24]) {
  static const char prefix[] = "\"version\":\"";
  const char *value = strstr(response, prefix);
  assert(value);
  value += sizeof(prefix) - 1;
  assert(strcspn(value, "\"") == 16);
  memcpy(version, value, 16);
  version[16] = 0;
}

static void read_text(const char *root, const char *name, char version[24]) {
  http_request_t request = {.fd = -1};
  snprintf(request.query, sizeof(request.query), "path=%s/%s", root, name);
  assert(!text_read_request(&request));
  if (response_status != 200) fprintf(stderr, "read_text %d %s\n", response_status, response);
  assert(response_status == 200 && strstr(response, "\"writable\":true"));
  extract_version(version);
}

static void save_text(const char *root, const char *name, const char *text,
                       const char *version, int expected_status) {
  http_request_t request = {.fd = -1};
  snprintf(request.query, sizeof(request.query), "path=%s/%s&version=%s", root, name, version);
  assert(!transfer_text_save_request(&request, text, strlen(text), strlen(text)));
  if (response_status != expected_status) fprintf(stderr, "save_text %d %s\n", response_status, response);
  assert(response_status == expected_status && !atomic_load(&g_job.busy));
}

static void create_text(const char *root, const char *name, const char *approval, int status) {
  http_request_t request = {.fd = -1};
  char form[192];
  snprintf(form, sizeof(form), "path=%s&name=%s%s", root, name, approval);
  assert(!transfer_text_create_request(&request, form, strlen(form), strlen(form)));
  if (response_status != status) fprintf(stderr, "create_text %d %s\n", response_status, response);
  assert(response_status == status && !atomic_load(&g_job.busy));
}

int main(int argc, char **argv) {
  assert(argc == 5);
  bfpilot_net_record_t record = {.protocol = "ftp", .base = "/media", .label = "Owned editor test"};
  snprintf(record.server, sizeof(record.server), "%s", argv[1]);
  snprintf(record.user, sizeof(record.user), "%s", argv[2]);
  snprintf(record.password, sizeof(record.password), "%s", argv[3]);
  assert(!bfpilot_net_record_save(&record, 0));
  char root[32], before[24], current[24];
  snprintf(root, sizeof(root), "/net/%s", record.id);

  read_text(root, "Résumé.txt", before);
  save_text(root, "Résumé.txt", "first\nsecond\n", before, 200);
  extract_version(current);
  assert(strcmp(before, current));
  save_text(root, "Résumé.txt", "stale", before, 409);
  assert(strstr(response, "reload before saving"));
  read_text(root, "Résumé.txt", before);
  assert(!strcmp(before, current) && strstr(response, "first\\r\\nsecond\\r\\n"));

  create_text(root, "new.txt", "", 403);
  create_text(root, "new.txt", "&ftpPublish=1", 201);
  extract_version(before);
  read_text(root, "new.txt", current);
  assert(!strcmp(before, current) && strstr(response, "\"size\":0"));
  create_text(root, "new.txt", "&ftpPublish=1", 409);

  if (!strcmp(argv[4], "faults")) {
    create_text(root, "race-create.txt", "&ftpPublish=1", 409);
    read_text(root, "race-create.txt", current);
    assert(strstr(response, "new external file"));

    read_text(root, "race.txt", before);
    save_text(root, "race.txt", "trigger race", before, 409);
    assert(strstr(response, "changed during save"));
    read_text(root, "race.txt", current);
    assert(strcmp(before, current) && strstr(response, "external"));

    read_text(root, "lost.txt", before);
    save_text(root, "lost.txt", "published", before, 502);
    assert(strstr(response, "\"stage\":\"/net/") && strstr(response, "BFpilot-upload-"));
    read_text(root, "lost.txt", current);
    assert(strcmp(before, current) && strstr(response, "published"));
  }
  assert(!bfpilot_net_record_remove(record.id));
  bfpilot_net_record_clear(&record);
  puts("PASS FTP editor creation, stale save, preserved CRLF and version readback");
  return 0;
}
