/* Build on POSIX with -ffunction-sections -fdata-sections,
 * src/path_ops.c src/url_codec.c and -Wl,--gc-sections,--wrap=fsync -pthread.
 * The network layer is modeled; storage and request handlers are real. */
#include <assert.h>
#include "../src/paths.h"

static char test_root[] = "/tmp/bfpilot-shortcuts-XXXXXX";
static char records_path[128], staging_path[128];
#undef BFPILOT_DATA_ROOT
#undef BFPILOT_DATA_DIR
#undef BFPILOT_SHORTCUTS_PATH
#undef BFPILOT_SHORTCUTS_TMP
#define BFPILOT_DATA_ROOT "/"
#define BFPILOT_DATA_DIR "/tmp"
#define BFPILOT_SHORTCUTS_PATH records_path
#define BFPILOT_SHORTCUTS_TMP staging_path
#include "../src/transfer.c"
__attribute__((weak)) void bfpilot_notify_job(const char *title, const char *detail, long elapsed_ms) { (void)title; (void)detail; (void)elapsed_ms; }

static const char share[] = "/smb/1234567890abcdef/Share/";
static _Thread_local int status;
static int offline, fail_sync;

void bfpilot_log(const char *format, ...) { (void)format; }

int websrv_get_query_arg(const http_request_t *request, const char *name,
                        char *out, size_t size) {
  return bfpilot_form_arg(request->query, name, out, size);
}

int websrv_send(int fd, int code, const char *mime, const void *data, size_t size) {
  (void)fd;
  assert(!strcmp(mime, "application/json") && data && size);
  status = code;
  return 0;
}

int bfpilot_smb_path(const char *path) { return !strncmp(path, "/smb/", 5); }

int bfpilot_smb_validate_path(const char *path) {
  return strncmp(path, share, strlen(share)) ? -EINVAL : 0;
}

int bfpilot_io_virtual_path(const char *path) { return bfpilot_smb_path(path); }
int bfpilot_io_validate_virtual_path(const char *path) {
  return bfpilot_smb_validate_path(path);
}

struct bfpilot_io { int active; };

int bfpilot_io_endpoint(const char *path, bfpilot_io_t **out) {
  static bfpilot_io_t endpoint = {1};
  assert(bfpilot_smb_validate_path(path) == 0);
  *out = offline ? NULL : &endpoint;
  return offline ? -ETIMEDOUT : 0;
}

int bfpilot_io_lstat(bfpilot_io_t *endpoint, const char *path, struct stat *out) {
  assert(endpoint->active);
  memset(out, 0, sizeof(*out));
  out->st_mode = strstr(path, "file.txt") ? S_IFREG : S_IFDIR;
  return 0;
}

void bfpilot_io_end(bfpilot_io_t *endpoint) { (void)endpoint; }

int __real_fsync(int fd);
int __wrap_fsync(int fd) {
  if(!fail_sync) return __real_fsync(fd);
  errno = ENOSPC;
  return -1;
}

static int update(enum shortcut_action action, const char *path, const char *label) {
  http_request_t request = {.fd = -1};
  assert(snprintf(request.query, sizeof(request.query), "path=%s&label=%s",
                  path, label) < (int)sizeof(request.query));
  assert(update_shortcut_request(&request, action) == 0);
  return status;
}

static void *register_folder(void *arg) {
  char path[160];
  snprintf(path, sizeof(path), "%s%s", share, (const char *)arg);
  assert(update(SHORTCUT_ADD, path, arg) == 200);
  return NULL;
}

int main(void) {
  assert(mkdtemp(test_root));
  snprintf(records_path, sizeof(records_path), "%s/shortcuts.txt", test_root);
  snprintf(staging_path, sizeof(staging_path), "%s/shortcuts.tmp", test_root);
  FILE *legacy = fopen(records_path, "w");
  assert(legacy && fprintf(legacy, "Local folder\t%s\n", test_root) > 0);
  assert(fclose(legacy) == 0);

  assert(update(SHORTCUT_ADD, "/smb/1234567890abcdef/Share/file.txt", "") == 404);
  assert(update(SHORTCUT_ADD, "/smb/1234567890abcdef/Share/R%C3%A9sum%C3%A9", "Saved") == 200);
  shortcut_entry_t entries[BFPILOT_MAX_SHORTCUTS];
  assert(read_shortcuts(entries, BFPILOT_MAX_SHORTCUTS) == 2);
  assert(!strcmp(entries[0].path, test_root) && !strcmp(entries[0].label, "Local folder"));
  assert(!strcmp(entries[1].path, "/smb/1234567890abcdef/Share/Résumé"));
  offline = 1;
  assert(update(SHORTCUT_ADD, entries[1].path, "Offline") == 502);
  assert(update(SHORTCUT_RENAME, entries[1].path, "Offline") == 200);
  assert(read_shortcuts(entries, BFPILOT_MAX_SHORTCUTS) == 2);
  assert(!strcmp(entries[1].label, "Offline"));
  fail_sync = 1;
  assert(update(SHORTCUT_REMOVE, entries[1].path, "") == 500);
  assert(access(staging_path, F_OK) == -1 && errno == ENOENT);
  assert(read_shortcuts(entries, BFPILOT_MAX_SHORTCUTS) == 2);
  fail_sync = 0;
  assert(update(SHORTCUT_REMOVE, entries[1].path, "") == 200);
  assert(read_shortcuts(entries, BFPILOT_MAX_SHORTCUTS) == 1);
  offline = 0;

  const char *folders[] = {"a", "b", "c", "d", "e", "f", "g", "h"};
  pthread_t workers[sizeof(folders) / sizeof(folders[0])];
  for(size_t i = 0; i < sizeof(folders) / sizeof(folders[0]); i++)
    assert(pthread_create(&workers[i], NULL, register_folder, (void *)folders[i]) == 0);
  for(size_t i = 0; i < sizeof(folders) / sizeof(folders[0]); i++)
    assert(pthread_join(workers[i], NULL) == 0);
  assert(read_shortcuts(entries, BFPILOT_MAX_SHORTCUTS) == 9);
  assert(!strcmp(entries[0].path, test_root));
  assert(unlink(records_path) == 0 && rmdir(test_root) == 0);
  puts("PASS legacy, Unicode, regular-file rejection, offline rename/remove, failed sync, concurrent saves");
  return 0;
}
