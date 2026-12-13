/* Ordinary editor request handlers against an owned WebDAV fixture. */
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
  size_t length = strcspn(value, "\"");
  assert(length == 0 || length == 16);
  memcpy(version, value, length);
  version[length] = 0;
}

static void read_text(const char *root, const char *name, int writable, char version[24]) {
  http_request_t request = {.fd = -1};
  snprintf(request.query, sizeof(request.query), "path=%s/%s", root, name);
  assert(!text_read_request(&request) && response_status == 200);
  assert(strstr(response, writable ? "\"writable\":true" : "\"writable\":false"));
  extract_version(version);
  assert(!!version[0] == writable);
}

static void save_text(const char *root, const char *name, const char *text,
                       const char *version, int expected_status) {
  http_request_t request = {.fd = -1};
  snprintf(request.query, sizeof(request.query), "path=%s/%s&version=%s",
           root, name, version);
  assert(!transfer_text_save_request(&request, text, strlen(text), strlen(text)));
  assert(response_status == expected_status && !atomic_load(&g_job.busy));
}

static void create_text(const char *root, const char *name, int expected_status) {
  http_request_t request = {.fd = -1};
  char form[192];
  snprintf(form, sizeof(form), "path=%s&name=%s", root, name);
  assert(!transfer_text_create_request(&request, form, strlen(form), strlen(form)));
  assert(response_status == expected_status && !atomic_load(&g_job.busy));
}

static void check_bytes(const char *root, const char *name, const char *wanted) {
  bfpilot_io_t *endpoint = NULL;
  bfpilot_dav_text_version_t tag;
  char path[160], *bytes = NULL;
  size_t length = 0;
  snprintf(path, sizeof(path), "%s/%s", root, name);
  assert(!bfpilot_io_endpoint(path, &endpoint));
  assert(!bfpilot_io_dav_text_get(endpoint, path, BFPILOT_TEXT_MAX_SIZE,
                                  &bytes, &length, &tag));
  assert(length == strlen(wanted) && !memcmp(bytes, wanted, length));
  free(bytes);
  bfpilot_io_end(endpoint);
}

int main(int argc, char **argv) {
  bfpilot_net_record_t record = {.protocol = "webdav", .base = "/media", .label = "Owned editor test"};
  assert(argc == 2 && strlen(argv[1]) < sizeof(record.server));
  strcpy(record.server, argv[1]);
  assert(!bfpilot_net_record_save(&record, 0));
  char root[32];
  snprintf(root, sizeof(root), "/net/%s", record.id);
  char version[24], updated[24];

  read_text(root, "Résumé.txt", 1, version);
  save_text(root, "Résumé.txt", "first\nsecond\n", version, 200);
  extract_version(updated);
  assert(updated[0] && strcmp(version, updated));
  check_bytes(root, "Résumé.txt", "first\r\nsecond\r\n");
  save_text(root, "Résumé.txt", "stale", version, 409);
  assert(strstr(response, "reload before saving"));
  check_bytes(root, "Résumé.txt", "first\r\nsecond\r\n");
  save_text(root, "Résumé.txt", "replacement\n", updated, 200);
  check_bytes(root, "Résumé.txt", "replacement\r\n");
  puts("PASS text read/save through normal request handlers, Unicode, CRLF, version advance and stale rejection");

  read_text(root, "race.txt", 1, version);
  save_text(root, "race.txt", "my changes", version, 409);
  assert(strstr(response, "changed during save"));
  check_bytes(root, "race.txt", "external");
  puts("PASS WebDAV If-Match closes the race after BFpilot's last read");

  read_text(root, "weak.txt", 0, version);
  save_text(root, "weak.txt", "replacement", version, 409);
  assert(strstr(response, "no strong text version"));
  read_text(root, "no-etag.txt", 0, version);
  read_text(root, "duplicate-tag.txt", 0, version);
  check_bytes(root, "weak.txt", "plain");
  puts("PASS weak, missing and ambiguous validators keep preview available and disable writes");

  create_text(root, "new.txt", 201);
  extract_version(version);
  assert(version[0]);
  check_bytes(root, "new.txt", "");
  create_text(root, "Résumé.txt", 409);
  check_bytes(root, "Résumé.txt", "replacement\r\n");
  puts("PASS atomic create-only HTTP condition preserves the existing file");

  read_text(root, "unconfirmed.txt", 1, version);
  save_text(root, "unconfirmed.txt", "published", version, 502);
  assert(strstr(response, "save outcome unknown"));
  check_bytes(root, "unconfirmed.txt", "published");
  read_text(root, "unconfirmed.txt", 1, updated);
  assert(strcmp(version, updated));
  puts("PASS deliberate lost PUT reply stays unconfirmed with accepted bytes and a fresh version after reload");

  assert(!bfpilot_net_record_remove(record.id));
  return 0;
}
