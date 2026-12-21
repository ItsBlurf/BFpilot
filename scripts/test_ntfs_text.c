#include <pthread.h>
#include <sys/socket.h>
/* Exercise the ordinary editor requests against a writable NTFS image. */
#include <assert.h>
#include "../src/transfer.c"
__attribute__((weak)) void bfpilot_notify_job(const char *title, const char *detail, long elapsed_ms) { (void)title; (void)detail; (void)elapsed_ms; }
#include "../src/ntfs_routes.h"

static int response_status;
static char response[8192];
void bfpilot_log(const char *format, ...) { (void)format; }
void bfpilot_search_mark_stale(const char *reason) { (void)reason; }
/* Path classes as remote_io.c reports them in an NTFS-only build. */
int bfpilot_io_virtual_path(const char *path) { return bfpilot_ntfs_path(path); }
int bfpilot_smb_path(const char *path) { (void)path; return 0; }
int bfpilot_io_network_path(const char *path) { (void)path; return 0; }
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


/* Local tree for the import cases. */
static void put(const char *path, const char *data, size_t size) {
  FILE *out = fopen(path, "wb");
  assert(out && fwrite(data, 1, size, out) == size && !fclose(out));
}

static void image_root(char root[64]) {
  char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1];
  struct bfntfs_entry entry;
  assert(!bfpilot_ntfs_mount_root(generation, &entry));
  snprintf(root, 64, "/@ntfs-image/%s", generation);
}

/* The image file under the current generation must hold exactly data. */
static void image_bytes(const char *relative, const char *data, size_t size) {
  char root[64], path[512];
  image_root(root);
  snprintf(path, sizeof(path), "%s/%s", root, relative);
  struct bfntfs_entry entry;
  int rc = bfpilot_ntfs_resolve(path, &entry);
  if (rc) fprintf(stderr, "resolve %s %d\n", path, rc);
  assert(!rc && entry.kind == BFNTFS_FILE && entry.size == size);
  char *buffer = malloc(size + 1);
  size_t used = 0;
  while (used < size) {
    ssize_t n = bfpilot_ntfs_read_entry(path, entry.id, used, buffer + used, size - used);
    assert(n > 0);
    used += (size_t)n;
  }
  assert(!memcmp(buffer, data, size));
  free(buffer);
}

static int image_has(const char *relative) {
  char root[64], path[512];
  image_root(root);
  snprintf(path, sizeof(path), "%s/%s", root, relative);
  struct bfntfs_entry entry;
  return !bfpilot_ntfs_resolve(path, &entry);
}

/* Start a copy or move job and wait for it; returns the job errno. */
static int import(const char *src, const char *dst, int move, int overwrite, int expected) {
  http_request_t request = {.fd = -1};
  assert(!spawn_copy_or_move_values(&request, move, src, dst, overwrite, "", 0, 0, "", ""));
  if (response_status != expected) fprintf(stderr, "import %d %s\n", response_status, response);
  assert(response_status == expected);
  if (expected != 200) return 0;
  while (atomic_load(&g_job.busy)) usleep(2000);
  int error = atomic_load(&g_job.last_errno);
  if (error) fprintf(stderr, "import job errno=%d error=%s\n", error, g_job.error);
  return error;
}


/* Volume selection through the route, without the test environment. */
static void volume(const char *method, const char *query, int expected) {
  http_request_t request = {.fd = -1};
  snprintf(request.method, sizeof(request.method), "%s", method);
  snprintf(request.path, sizeof(request.path), "/api/fs/ntfs/volume");
  snprintf(request.query, sizeof(request.query), "%s", query);
  int result = -1;
  assert(bfpilot_ntfs_route(&request, &result) && !result);
  if (response_status != expected) fprintf(stderr, "volume %s %s -> %d %s\n", method, query, response_status, response);
  assert(response_status == expected);
}

static int select_mode(const char *bare, const char *partitioned, const char *scratch) {
  char file[600], other[600], query[1400];
  snprintf(file, sizeof(file), "%s/ntfs-volume.conf", scratch);
  setenv("BFPILOT_NTFS_SELECTION_FILE", file, 1);
  unsetenv("BFPILOT_NTFS_IMAGE_PATH");
  unsetenv("BFPILOT_NTFS_IMAGE_WRITABLE");
  char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1], first[BFPILOT_NTFS_GENERATION_LENGTH + 1];
  struct bfntfs_entry entry;
  volume("GET", "", 200);
  assert(strstr(response, "\"selected\":false") && strstr(response, "\"root\":\"/@ntfs-image\""));
  assert(bfpilot_ntfs_mount_root(generation, &entry) == -ENODEV);

  /* Refusals: not NTFS, missing, virtual path, no arguments. */
  snprintf(other, sizeof(other), "%s/zero.img", scratch);
  FILE *zero = fopen(other, "wb");
  assert(zero && !ftruncate(fileno(zero), 4 << 20) && !fclose(zero));
  snprintf(query, sizeof(query), "path=%s", other);
  volume("POST", query, 400);
  if (!strstr(response, "No NTFS volume")) fprintf(stderr, "zero reply %s\n", response);
  assert(strstr(response, "No NTFS volume"));
  snprintf(query, sizeof(query), "path=%s/missing.img", scratch);
  volume("POST", query, 404);
  volume("POST", "path=/@ntfs-image/x", 400);
  volume("POST", "", 400);
  assert(access(file, F_OK) && errno == ENOENT);

  char temp[640], selected[1024];
  int writable = 0;
  snprintf(temp, sizeof(temp), "%s.tmp", file);
  assert(!symlink(other, temp));
  FILE *invalid = fopen(file, "w");
  assert(invalid && fprintf(invalid, "BFNTFS1\n%s\n512 0 2\n", bare) > 0 && !fclose(invalid));
  assert(bfpilot_ntfs_selected_volume(selected, &writable) == -EINVAL);
  assert(!unlink(file) && !symlink(other, file));
  assert(bfpilot_ntfs_selected_volume(selected, &writable) == -ELOOP);
  assert(!unlink(file));

  /* A bare volume, read-only. */
  snprintf(query, sizeof(query), "path=%s", bare);
  volume("POST", query, 200);
  assert(strstr(response, "\"selected\":true") && strstr(response, "\"writable\":false"));
  assert(!bfpilot_ntfs_mount_root(first, &entry) && !bfpilot_ntfs_folder_creation_enabled());
  struct stat sentinel;
  assert(!lstat(temp, &sentinel) && S_ISLNK(sentinel.st_mode));
  assert(!stat(other, &sentinel) && sentinel.st_size == (4 << 20));
  assert(!unlink(temp));

  /* A partitioned disk, writable: the first NTFS partition is found and the
   * earlier generation becomes stale. */
  snprintf(query, sizeof(query), "path=%s&writable=1", partitioned);
  volume("POST", query, 200);
  assert(strstr(response, "\"writable\":true"));
  assert(!bfpilot_ntfs_mount_root(generation, &entry) && strcmp(generation, first));
  assert(bfpilot_ntfs_folder_creation_enabled());
  char stale[64];
  snprintf(stale, sizeof(stale), "/@ntfs-image/%s", first);
  assert(bfpilot_ntfs_resolve(stale, &entry) == -ESTALE);
  FILE *saved = fopen(file, "r");
  char magic[16];
  assert(saved && fgets(magic, sizeof(magic), saved) && !strcmp(magic, "BFNTFS1\n") && !fclose(saved));

  /* A package source lease blocks switching and clearing. */
  char held[64];
  snprintf(held, sizeof(held), "/@ntfs-image/%s", generation);
  struct bfpilot_ntfs_lease *lease = NULL;
  assert(!bfpilot_ntfs_lease_acquire(held, &lease));
  snprintf(query, sizeof(query), "path=%s", bare);
  volume("POST", query, 409);
  assert(strstr(response, "package source"));
  volume("POST", "clear=1", 409);
  bfpilot_ntfs_lease_release(lease);
  assert(!bfpilot_ntfs_mount_root(first, &entry) && !strcmp(first, generation));

  /* Clearing removes the volume. */
  volume("POST", "clear=1", 200);
  assert(strstr(response, "\"selected\":false") && access(file, F_OK));
  assert(bfpilot_ntfs_mount_root(generation, &entry) == -ENODEV);
  puts("PASS NTFS volume selection: refusals, bare read-only, partitioned writable, stale switch, lease refusal and clear");
  return 0;
}

/* The fill hands the writer a full buffer even when the body arrives in
 * separate packets, so each journaled write covers more than one packet. */
static int body_writer;
static void *send_late(void *unused) {
  (void)unused;
  char piece[1000];
  memset(piece, 'b', sizeof(piece));
  usleep(50000);
  assert(send(body_writer, piece, sizeof(piece), 0) == (ssize_t)sizeof(piece));
  usleep(50000);
  assert(send(body_writer, piece, sizeof(piece), 0) == (ssize_t)sizeof(piece));
  return NULL;
}

static void fill_coalesces(void) {
  int pair[2];
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
  body_writer = pair[1];
  http_request_t request = {.fd = pair[0]};
  char first[1000], got[4096];
  memset(first, 'a', sizeof(first));
  assert(send(pair[1], first, sizeof(first), 0) == (ssize_t)sizeof(first));
  struct ntfs_upload_body body = {.req = &request, .initial = "hd", .initial_left = 2, .remaining = 3002};
  pthread_t thread;
  assert(!pthread_create(&thread, NULL, send_late, NULL));
  ptrdiff_t n = ntfs_upload_fill(&body, got, sizeof(got));
  assert(!pthread_join(thread, NULL));
  if (n != 3002) fprintf(stderr, "fill returned %td\n", n);
  assert(n == 3002 && body.remaining == 0 && body.received == 3002);
  assert(!memcmp(got, "hd", 2) && got[2] == 'a' && got[1001] == 'a' && got[1002] == 'b' && got[3001] == 'b');
  assert(ntfs_upload_fill(&body, got, sizeof(got)) == 0);
  /* An early end hands over what arrived, then reports the reset. */
  body = (struct ntfs_upload_body){.req = &request, .remaining = 5000};
  assert(send(pair[1], first, 400, 0) == 400 && !shutdown(pair[1], SHUT_WR));
  assert(ntfs_upload_fill(&body, got, sizeof(got)) == 400);
  assert(ntfs_upload_fill(&body, got, sizeof(got)) == 0 && body.receive_errno == ECONNRESET);
  close(pair[0]);
  close(pair[1]);
}

/* The slow-client floor releases trickling senders but not a weak link. */
static void slow_floor(void) {
  struct ntfs_upload_body body = {0};
  body.waited_ms = 19000; body.received = 0;
  assert(!ntfs_upload_too_slow(&body));             /* inside the grace period */
  body.waited_ms = 80000; body.received = 84 * 1024 * 80;
  assert(!ntfs_upload_too_slow(&body));             /* 84 KiB/s console Wi-Fi */
  body.waited_ms = 80000; body.received = 1024 * 60;
  assert(ntfs_upload_too_slow(&body));              /* ~1 KiB/s trickle */
  body.waited_ms = 30000; body.received = 16 * 1024 * 10 + 1;
  assert(!ntfs_upload_too_slow(&body));             /* just above the floor */
  body.received = 16 * 1024 * 10 - 1;
  assert(ntfs_upload_too_slow(&body));              /* just below it */
}

int main(int argc, char **argv) {
  if (argc == 5 && !strcmp(argv[1], "select")) return select_mode(argv[2], argv[3], argv[4]);
  slow_floor();
  fill_coalesces();
  puts("PASS NTFS upload fill gathers separate packets into one writer buffer");
  puts("PASS NTFS slow-client floor keeps 84 KiB/s links and releases trickles");
  char generation[BFPILOT_NTFS_GENERATION_LENGTH + 1], root[64], path[256], folder[256];
  char version[24], saved[24], again[24];
  setvbuf(stdout, NULL, _IONBF, 0);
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
  /* Copy and move from console storage into the image. */
  char local[] = "/tmp/bf-ntfs-import-XXXXXX", name[512];
  assert(mkdtemp(local));
  static char big[300 * 1024 + 7];
  for (size_t i = 0; i < sizeof(big); i++) big[i] = (char)(i * 131 + 7);
  snprintf(name, sizeof(name), "%s/Tree-ü", local); assert(!mkdir(name, 0700));
  snprintf(name, sizeof(name), "%s/Tree-ü/a.txt", local); put(name, "alpha\n", 6);
  snprintf(name, sizeof(name), "%s/Tree-ü/sub", local); assert(!mkdir(name, 0700));
  snprintf(name, sizeof(name), "%s/Tree-ü/sub/big.bin", local); put(name, big, sizeof(big));
  snprintf(name, sizeof(name), "%s/Tree-ü/empty", local); assert(!mkdir(name, 0700));
  image_root(root);
  snprintf(name, sizeof(name), "%s/Tree-ü", local);
  assert(!import(name, root, 0, 0, 200));
  image_bytes("Tree-ü/a.txt", "alpha\n", 6);
  image_bytes("Tree-ü/sub/big.bin", big, sizeof(big));
  assert(image_has("Tree-ü/empty"));
  assert(strncmp(g_job.destination, root, strlen(root)));  /* reports the new generation */
  /* A second copy without overwrite is refused before any job starts. */
  image_root(root);
  import(name, root, 0, 0, 409);
  /* An overwrite replaces changed files and keeps the rest. */
  snprintf(name, sizeof(name), "%s/Tree-ü/a.txt", local); put(name, "beta beta\n", 10);
  snprintf(name, sizeof(name), "%s/Tree-ü", local);
  assert(!import(name, root, 0, 1, 200));
  image_bytes("Tree-ü/a.txt", "beta beta\n", 10);
  image_bytes("Tree-ü/sub/big.bin", big, sizeof(big));
  /* A stale destination generation fails the job without writing. */
  char old_root[64];
  snprintf(old_root, sizeof(old_root), "%s", root);
  snprintf(name, sizeof(name), "%s/single.txt", local); put(name, "one\n", 4);
  image_root(root);
  assert(strcmp(old_root, root));
  assert(import(name, old_root, 0, 0, 200) == ESTALE);
  assert(!image_has("single.txt"));
  /* Move: the local file goes only after the image holds it. */
  image_root(root);
  assert(!import(name, root, 1, 0, 200));
  image_bytes("single.txt", "one\n", 4);
  struct stat gone;
  assert(lstat(name, &gone) && errno == ENOENT);
  /* A link inside the source tree stops the job; earlier entries stay. */
  snprintf(name, sizeof(name), "%s/Linked", local); assert(!mkdir(name, 0700));
  snprintf(name, sizeof(name), "%s/Linked/first.txt", local); put(name, "1", 1);
  snprintf(name, sizeof(name), "%s/Linked/zlink", local); assert(!symlink("first.txt", name));
  snprintf(name, sizeof(name), "%s/Linked", local);
  image_root(root);
  assert(import(name, root, 0, 0, 200) == EOPNOTSUPP);
  assert(strstr(g_job.error, "links"));
  /* Copies inside an image and moves out of it are refused. */
  image_root(root);
  snprintf(path, sizeof(path), "%s/single.txt", root);
  import(path, root, 0, 1, 409);
  import(path, local, 1, 0, 409);
  puts("PASS NTFS copy and move into the image, overwrite merge, stale and link refusal");

  /* Whole-second timestamps and a refused futimens: back-to-back writes
   * must still publish a new generation each time. */
  extern int bfpilot_ntfs_identity_test_hold;
  bfpilot_ntfs_identity_test_hold = 1;
  char before[BFPILOT_NTFS_GENERATION_LENGTH + 1], held_next[BFPILOT_NTFS_GENERATION_LENGTH + 1];
  char target[256];
  const char *stage = "";
  assert(!bfpilot_ntfs_mount_root(before, &entry));
  snprintf(path, sizeof(path), "/@ntfs-image/%s/single.txt", before);
  snprintf(target, sizeof(target), "/@ntfs-image/%s/held-a.txt", before);
  int rc = bfpilot_ntfs_rename(path, target, held_next, &stage);
  if (rc) fprintf(stderr, "held rename rc=%d stage=%s\n", rc, stage);
  assert(!rc && held_next[0] && strcmp(held_next, before));
  assert(!bfpilot_ntfs_mount_root(generation, &entry) && !strcmp(generation, held_next));
  snprintf(path, sizeof(path), "/@ntfs-image/%s/held-a.txt", held_next);
  snprintf(target, sizeof(target), "/@ntfs-image/%s/held-b.txt", held_next);
  char second[BFPILOT_NTFS_GENERATION_LENGTH + 1];
  rc = bfpilot_ntfs_rename(path, target, second, &stage);
  if (rc) fprintf(stderr, "second rename rc=%d stage=%s\n", rc, stage);
  assert(!rc);
  assert(strcmp(second, held_next) && strcmp(second, before));
  assert(!bfpilot_ntfs_mount_root(generation, &entry) && !strcmp(generation, second));
  /* Restore the name the NTFS-3G readback expects. */
  snprintf(path, sizeof(path), "/@ntfs-image/%s/held-b.txt", second);
  snprintf(target, sizeof(target), "/@ntfs-image/%s/single.txt", second);
  rc = bfpilot_ntfs_rename(path, target, held_next, &stage);
  if (rc) fprintf(stderr, "restore rename rc=%d stage=%s\n", rc, stage);
  assert(!rc);
  bfpilot_ntfs_identity_test_hold = 0;
  puts("PASS NTFS writes publish new generations without usable timestamps");
  return 0;
}
