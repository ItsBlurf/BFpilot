/* Host filesystem and fault-injection coverage for directory operations.
 * Build with -ffunction-sections -fdata-sections, src/fs_at.c, src/path_ops.c,
 * src/url_codec.c and -Wl,--gc-sections,--wrap=readdir,--wrap=bfpilot_fs_fstatat.
 */
#include "../src/transfer.c"
__attribute__((weak)) void bfpilot_notify_job(const char *title, const char *detail, long elapsed_ms) { (void)title; (void)detail; (void)elapsed_ms; }

static enum { NO_FAULT, READ_ERROR, VANISHED_ENTRY, STAT_ERROR, CANCEL } fault;
static unsigned entries_read;
static int response_status;
static char response[1024];
static const char *listing_path;

struct dirent *__real_readdir(DIR *dir);
struct dirent *__wrap_readdir(DIR *dir) {
  if(fault == READ_ERROR && entries_read == 1) {
    errno = EIO;
    return NULL;
  }
  struct dirent *entry = __real_readdir(dir);
  if(entry && strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) {
    entries_read++;
    if(fault == CANCEL && entries_read == 1) atomic_store(&g_job.cancel, 1);
  }
  return entry;
}

int __real_bfpilot_fs_fstatat(int dir, const char *path, struct stat *st, int flags);
int __wrap_bfpilot_fs_fstatat(int dir, const char *path, struct stat *st, int flags) {
  if(!strcmp(path, "second") && (fault == VANISHED_ENTRY || fault == STAT_ERROR)) {
    errno = fault == VANISHED_ENTRY ? ENOENT : ESTALE;
    return -1;
  }
  return __real_bfpilot_fs_fstatat(dir, path, st, flags);
}

int websrv_get_query_arg(const http_request_t *req, const char *name,
                         char *out, size_t size) {
  (void)req;
  if(strcmp(name, "path")) return 0;
  return snprintf(out, size, "%s", listing_path) < (int)size;
}

int websrv_send(int fd, int status, const char *mime, const void *data, size_t size) {
  (void)fd;
  (void)mime;
  response_status = status;
  if(size >= sizeof(response)) return -1;
  memcpy(response, data, size);
  response[size] = 0;
  return 0;
}

int bfpilot_smb_path(const char *path) {
  (void)path;
  return 0;
}

int bfpilot_io_network_path(const char *path) {
  (void)path;
  return 0;
}

int bfpilot_smb_list(const char *path, int (*entry)(const bfpilot_smb_entry_t *, void *),
                     void *context) {
  (void)path;
  (void)entry;
  (void)context;
  return -ENOSYS;
}

static int make_file(const char *directory, const char *name) {
  char path[256];
  int rc = snprintf(path, sizeof(path), "%s/%s", directory, name);
  if(rc < 0 || rc >= (int)sizeof(path)) return -1;
  int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
  return fd < 0 ? -1 : close(fd);
}

static int failures;
static void check(const char *name, int passed) {
  printf("%s %s\n", passed ? "PASS" : "FAIL", name);
  failures += !passed;
}

int main(void) {
  char root[] = "/tmp/bfpilot-directory-recovery-XXXXXX";
  if(!mkdtemp(root)) return 2;
  char staged[128], final[128];
  snprintf(staged, sizeof(staged), "%s/staged", root);
  snprintf(final, sizeof(final), "%s/final", root);
  struct stat st;
  if(mkdir(staged, 0700) || mkdir(final, 0700) || stat(final, &st) ||
     make_file(staged, "first") || make_file(staged, "second") ||
     make_file(final, "first")) return 2;

  listing_path = staged;
  http_request_t req = {0};
  check("local listing returns all entries on success",
        list_request(&req) == 0 && response_status == 200 &&
        strstr(response, "\"first\"") && strstr(response, "\"second\""));
  fault = READ_ERROR;
  entries_read = 0;
  check("directory read failure discards the partially built listing",
        list_request(&req) == 0 && response_status == 500 &&
        strstr(response, strerror(EIO)) && !strstr(response, "entries"));
  fault = VANISHED_ENTRY;
  check("an entry removed during listing is safely skipped",
        list_request(&req) == 0 && response_status == 200 &&
        strstr(response, "\"first\"") && !strstr(response, "\"second\""));
  fault = STAT_ERROR;
  check("a stale filesystem entry aborts the listing with its error",
        list_request(&req) == 0 && response_status == 500 &&
        strstr(response, strerror(ESTALE)) && !strstr(response, "entries"));

  struct remote_manifest before = {0};
  if(bfpilot_tree_walk(final, st.st_dev, snapshot_destination, NULL, &before)) return 2;
  qsort(before.records, before.count, sizeof(*before.records), remote_record_compare);
  fault = CANCEL;
  entries_read = 0;
  check("cancelling merge validation stops reading further entries",
        validate_staged_merge(staged, final, st.st_dev, &before) != 0 &&
        errno == ECANCELED && entries_read == 1);
  fault = NO_FAULT;
  atomic_store(&g_job.cancel, 0);
  check("retry validates the same stage without modifying either tree",
        validate_staged_merge(staged, final, st.st_dev, &before) == 0 &&
        make_file(final, "second") == 0);

  remote_manifest_free(&before);
  unsigned char octal[8], large[12];
  const unsigned char expected_large[12] = {0x80, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0};
  check("archive header keeps the exact fixed-width octal field",
        tar_put_number(octal, sizeof(octal), 07777777) == 0 &&
        !memcmp(octal, "7777777", sizeof(octal)));
  check("archive header keeps the exact base-256 field",
        tar_put_number(large, sizeof(large), 1ULL << 34) == 0 &&
        !memcmp(large, expected_large, sizeof(large)));

  char path[256];
  const char *directories[] = {staged, final};
  for(size_t i = 0; i < sizeof(directories) / sizeof(directories[0]); i++) {
    snprintf(path, sizeof(path), "%s/first", directories[i]);
    unlink(path);
    snprintf(path, sizeof(path), "%s/second", directories[i]);
    unlink(path);
    rmdir(directories[i]);
  }
  check("fixture is completely removed", rmdir(root) == 0);
  return failures != 0;
}
