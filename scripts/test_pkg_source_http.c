/* The request line of the package service, as the PS5 installer sends it. */
#include "../src/pkg_source_http.c"
#undef NDEBUG
#include <assert.h>
#include <sys/wait.h>
#include <unistd.h>
static const char body[] = "\177FIH0123456789";
static int acquired;
void bfpilot_log(const char *format, ...) { (void)format; }
int bfps_store_acquire(const char *token, bfps_source_handle_t *h) {
  assert(strlen(token) == 32 && token[0] == 'a'); acquired++;
  memset(h, 0, sizeof(*h)); h->stamp.size = sizeof(body) - 1; return 0;
}
void bfps_store_release(const bfps_source_handle_t *h) { (void)h; }
void bfps_store_touch(const bfps_source_handle_t *h) { (void)h; }
int bfps_stream_open(const bfps_source_handle_t *h, bfps_stream_t *s) { (void)h; memset(s, 0, sizeof(*s)); return 0; }
int bfps_stream_unchanged(bfps_stream_t *s) { (void)s; return 0; }
int bfps_stream_close(bfps_stream_t *s, int rc) { (void)s; return rc; }
static off_t at;
int bfpilot_io_seek(bfpilot_io_file_t *f, off_t o) { (void)f; at = o; return 0; }
ssize_t bfpilot_io_read(bfpilot_io_file_t *f, void *out, size_t n) { (void)f; memcpy(out, body + at, n); at += (off_t)n; return (ssize_t)n; }
int bfps_range_parse(const char *range, uint64_t size, bfpilot_pkg_source_range_t *r) {
  unsigned long a = 0, b = size - 1;
  r->partial = range != NULL;
  if (range) assert(sscanf(range, "bytes=%lu-%lu", &a, &b) == 2);
  r->first = a; r->count = b - a + 1; return 0;
}
static int get(const char *target, const char *more, const char *want) {
  int pair[2]; char out[2048]; size_t used = 0; ssize_t n;
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
  dprintf(pair[1], "GET %s HTTP/1.1\r\nHost: 127.0.0.1:9042\r\n%s\r\n", target, more);
  bfps_http_serve(pair[0]); close(pair[0]);
  while ((n = read(pair[1], out + used, sizeof(out) - 1 - used)) > 0) used += (size_t)n;
  close(pair[1]); out[used] = 0;
  char *text = strstr(out, "\r\n\r\n");
  assert(text && (!want || !strcmp(text + 4, want)));
  return atoi(out + 9);
}
#define T "/source/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.pkg"
int main(void) {
  assert(get(T, "", body) == 200);
  assert(get(T "?product=0287&serverIpAddr=127.0.0.1&r=000000", "", body) == 200);
  assert(get(T "?product=0287&serverIpAddr=127.0.0.1&r=000000", "Range: bytes=1-3\r\n", "FIH") == 206);
  assert(get(T "?", "", body) == 200);
  int before = acquired;
  assert(get("/source/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.pkgx?r=0", "", "") == 404);
  assert(get("/source/aaaa.pkg?" T, "", "") == 404);
  assert(get("/?" T, "", "") == 404);
  assert(acquired == before);
  puts("package source requests with the installer's query pass");
  return 0;
}
