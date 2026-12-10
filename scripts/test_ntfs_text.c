/* Exercise the ordinary editor requests against a writable NTFS image. */
#include <assert.h>
#include "../src/transfer.c"

static int response_status;
static char response[8192];
void bfpilot_log(const char *format, ...) { (void)format; }
void bfpilot_search_mark_stale(const char *reason) { (void)reason; }
/* Platform services the editor path never reaches. */
#include <execinfo.h>
void unused_stub(void) {
  void *frames[16];
  int count = backtrace(frames, 16);
  fputs("unexpected platform call", stderr);
  fputc(10, stderr);
  backtrace_symbols_fd(frames, count, 2);
  abort();
}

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

int websrv_send_error_json(int fd, int status, const char *message) {
  (void)fd;
  response_status = status;
  snprintf(response, sizeof(response), "{\"ok\":false,\"error\":\"%s\"}", message);
  return 0;
}

/* Copy a JSON string field of the last response. */
static void field(const char *name, char *out, size_t capacity) {
  char prefix[48];
  snprintf(prefix, sizeof(prefix), "\"%s\":\"", name);
  const char *value = strstr(response, prefix);
  assert(value);
  value += strlen(prefix);
  size_t length = strcspn(value, "\"");
  assert(length < capacity);
  memcpy(out, value, length);
  out[length] = 0;
}

static void read_text(const char *path, char version[24]) {
  http_request_t request = {.fd = -1};
  snprintf(request.query, sizeof(request.query), "path=%s", path);
  assert(!text_read_request(&request));
  if (response_status != 200) fprintf(stderr, "read_text %d %s\n", response_status, response);
  assert(response_status == 200 && strstr(response, "\"writable\":true"));
  field("version", version, 24);
}

static void save_text(const char *path, const char *text, const char *version, int expected) {
  http_request_t request = {.fd = -1};
  snprintf(request.query, sizeof(request.query), "path=%s&version=%s", path, version);
  assert(!transfer_text_save_request(&request, text, strlen(text), strlen(text)));
  if (response_status != expected) fprintf(stderr, "save_text %d %s\n", response_status, response);
  assert(response_status == expected && !atomic_load(&g_job.busy));
}

static void create_text(const char *folder, const char *name, int expected) {
  http_request_t request = {.fd = -1};
  char form[256];
  snprintf(form, sizeof(form), "path=%s&name=%s", folder, name);
  assert(!transfer_text_create_request(&request, form, strlen(form), strlen(form)));
  if (response_status != expected) fprintf(stderr, "create_text %d %s\n", response_status, response);
  assert(response_status == expected && !atomic_load(&g_job.busy));
}

int main(void) {
  char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1], root[64], path[256], folder[256];
  char version[24], saved[24], again[24];
  struct bfntfs_entry entry;
  assert(!bfpilot_ntfs_mount_root(generation, &entry));
  snprintf(root, sizeof(root), "/@ntfs-image/%s", generation);

  /* Create: a new empty file, reported under the new generation. */
  create_text(root, "Notes-収.txt", 201);
  field("path", path, sizeof(path));
  field("currentPath", folder, sizeof(folder));
  assert(strcmp(folder, root) && !strncmp(path, folder, strlen(folder)));
  assert(!strcmp(path + strlen(folder), "/Notes-収.txt"));
  field("version", version, sizeof(version));
  create_text(folder, "Notes-収.txt", 409);
  assert(strstr(response, "already has this name"));
  /* The old generation is refused. */
  create_text(root, "Other.txt", 409);

  /* Open and save; the reply moves the file to the next generation. */
  read_text(path, again);
  assert(!strcmp(again, version) && strstr(response, "\"size\":0"));
  save_text(path, "première ligne\nzweite Zeile\n", version, 200);
  char next[256];
  field("path", next, sizeof(next));
  field("version", saved, sizeof(saved));
  assert(strcmp(next, path) && strcmp(saved, version));
  /* The previous generation path is stale; the old version is refused. */
  save_text(path, "stale", version, 409);
  assert(strstr(response, "generation is stale"));
  {
    http_request_t request = {.fd = -1};
    snprintf(request.query, sizeof(request.query), "path=%s", path);
    assert(!text_read_request(&request) && response_status == 409 && strstr(response, "reload"));
  }
  save_text(next, "stale", version, 409);
  assert(strstr(response, "reload before saving"));
  read_text(next, again);
  assert(!strcmp(again, saved) && strstr(response, "première ligne"));

  /* A second save on the current generation succeeds again. */
  save_text(next, "final text\n", saved, 200);
  field("path", path, sizeof(path));
  read_text(path, again);
  assert(strstr(response, "final text"));

  /* Invalid UTF-8 is refused without writing. */
  save_text(path, "\xff\xfe", again, 415);
  read_text(path, version);
  assert(!strcmp(version, again));
  puts("PASS NTFS editor create, open, save, stale refusal and generation follow-up");
  return 0;
}
