/* Host-only fault injection. Run scripts/test_scan_errors.sh. */
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "../src/paths.h"
#include "../src/fs_at.h"
#include "../src/fs_errors.h"

#undef BFPILOT_DATA_DIR
#define BFPILOT_DATA_DIR "."
enum { NONE, LOOKUP, OPEN, READ, STAT, REMOVE, CANCEL };
static int fault, error_code, faults, after_fault;
static atomic_int loads;
static void cancel_scan(void);

static int fail(int operation) {
  if(faults) after_fault++;
  if(fault != operation || faults) return 0;
  faults++;
  errno = error_code;
  return 1;
}

static void inject(int operation, int err) {
  fault = operation;
  error_code = err;
  faults = after_fault = 0;
}

static void stopped(void) {
  assert(faults == 1 && after_fault == 0);
  inject(NONE, 0);
}

static FILE *test_fdopen(int fd, const char *mode) {
  if(mode[0] == 'r') {
    loads++;
    usleep(50000);
  }
  return fdopen(fd, mode);
}

static int test_lstat(const char *path, struct stat *st) {
  if(fail(LOOKUP)) return -1;
  return lstat(path, st);
}

static DIR *test_open(const char *path, const dev_t *dev) {
  if(fail(OPEN)) return NULL;
  return bfpilot_open_dir(path, dev);
}

static struct dirent *test_read(DIR *d) {
  if(fail(READ)) return NULL;
  return readdir(d);
}

static int test_stat(int fd, const char *name, struct stat *st, int flags) {
  if(fail(STAT)) return -1;
  if(fault == CANCEL) cancel_scan();
  return fstatat(fd, name, st, flags);
}

static int test_remove(int fd, const char *name, int flags) {
  if(fail(REMOVE)) return -1;
  return unlinkat(fd, name, flags);
}

#define fdopen test_fdopen
#define lstat test_lstat
#define bfpilot_open_dir test_open
#define readdir test_read
#define bfpilot_fs_fstatat test_stat
#define fstatat test_stat
#define unlinkat test_remove
#define bfpilot_fs_unlinkat test_remove
#include "../src/search.c"
#include "../src/fs.c"
#include "../src/packages.c"
#include "../src/app_settings.c"
#include "../src/storage.c"

static void cancel_scan(void) { g_search.cancel = 1; }
int websrv_exit_requested(void) { return 0; }
void bfpilot_log(const char *fmt, ...) {}
int websrv_send_error_json(int fd, int status, const char *msg) { return status; }
int websrv_send(int fd, int status, const char *mime, const void *data, size_t size) { return status; }
int ex_read_file(const char *p, size_t max, char **out, size_t *size) { return -ENOENT; }
int ex_send_error(const http_request_t *req, int status, const char *msg) { return status; }
int ex_send_json(const http_request_t *req, int status, jw_buf *b) { jw_free(b); return status; }
const char *const bfpilot_title_bases[BFPILOT_TITLE_BASES] = {".", ".", "."};
int bfpilot_title_lookup(const char *id, bfpilot_title_info_t *info) { return 0; }

static void *load_saved(void *arg) {
  search_ensure_index(1);
  search_index_t *idx = search_index_hold(NULL);
  assert(idx && idx->count == 300 && !strcmp(idx->entries[299].path, "/file299"));
  search_index_release(idx);
  return NULL;
}

static void saved_index(void) {
  search_index_t idx = {0};
  struct stat st = {.st_mode = S_IFREG};
  for(int i = 0; i < 300; i++) {
    char path[64];
    snprintf(path, sizeof(path), "/file%d", i);
    assert(!search_index_add(&idx, path, &st));
  }
  assert(!symlink("cache/a", BFPILOT_SEARCH_IDX_TMP));
  search_save_index(&idx);
  struct stat target;
  assert(!stat("cache/a", &target) && target.st_size == 0);
  assert(!unlink(BFPILOT_SEARCH_IDX_TMP));
  assert(!rename(BFPILOT_SEARCH_IDX, "saved"));
  assert(!symlink("saved", BFPILOT_SEARCH_IDX));
  assert(!search_load_index(1));
  assert(!unlink(BFPILOT_SEARCH_IDX) && !rename("saved", BFPILOT_SEARCH_IDX));
  assert(idx.saved);
  search_index_free_entries(&idx);

  g_search.reaper = 1; /* Do not start an idle background thread in a unit test. */
  pthread_t workers[8];
  for(int i = 0; i < 8; i++) assert(!pthread_create(&workers[i], NULL, load_saved, NULL));
  for(int i = 0; i < 8; i++) assert(!pthread_join(workers[i], NULL));
  assert(loads == 1);
}

static void rebuild(const char *path, int operation, int err) {
  search_index_t *old = g_search.index;
  crawler_arg_t *arg = calloc(1, sizeof(*arg));
  assert(arg);
  arg->global = operation == LOOKUP;
  strcpy(arg->root, path);
  g_search.running = 1;
  inject(operation, err);
  search_worker(arg);
  if(operation != CANCEL) stopped();
  assert(!g_search.running && g_search.index == old && g_search.last_errno == err);
}

int main(void) {
  char root[] = "/tmp/bfpilot-scan-XXXXXX";
  assert(mkdtemp(root) && !chdir(root));
  assert(!mkdir("app", 0700) && !mkdir("cache", 0700));
  assert(!fclose(fopen("cache/a", "wb")));
  assert(!fclose(fopen("cache/b", "wb")));
  saved_index();

  int errors[] = {EIO, ESTALE, EBADF, EFAULT};
  for(int i = 0; i < 4; i++) {
    int err = errors[i];
    for(int op = LOOKUP; op <= STAT; op++) rebuild(root, op, err);
    scan_t scan = {0};
    inject(LOOKUP, err);
    scan_drives(&scan);
    stopped();
    assert(scan.fatal == err && !scan.count);

    http_request_t req = {0};
    inject(READ, err);
    assert(titles_request(&req) == 500);
    stopped();
    DIR *dir = opendir(".");
    assert(dir);
    inject(STAT, err);
    assert(dir_json_request(&req, ".", dir, 0) == 500);
    stopped();
    inject(READ, err);
    assert(dir_html_request(&req, ".", dir) == 500);
    stopped();
    assert(!closedir(dir));

    for(int op = READ; op <= REMOVE; op++) {
      int failed;
      uint64_t bytes;
      inject(op, err);
      assert(cache_walk(1, &bytes, &failed) == -err);
      stopped();
      assert(!access("cache/a", F_OK) && !access("cache/b", F_OK));
    }
  }
  rebuild(root, CANCEL, ECANCELED);
  inject(NONE, 0);
  search_index_release(g_search.index);
  g_search.index = NULL;
  load_saved(NULL);
  search_index_release(g_search.index);
  g_search.index = NULL;
  assert(!truncate(BFPILOT_SEARCH_IDX, sizeof(idx_header_t)));
  assert(!search_load_index(1) && !search_load_index(0));
  assert(!unlink(BFPILOT_SEARCH_IDX));
  assert(!unlink(BFPILOT_SEARCH_CRAWL_LOG));
  assert(!unlink("cache/a") && !unlink("cache/b") && !rmdir("cache") && !rmdir("app"));
  assert(!chdir("/") && !rmdir(root));
  puts("PASS fatal scan errors, cancelled rebuild, shared disk load, damaged index");
  return 0;
}
