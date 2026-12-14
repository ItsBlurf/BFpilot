/* large_alloc.c, packed_blob.c, log_ring.h and the JSON record sizing.
 * Link with --wrap for the five allocation functions (see run_unit_tests.sh). */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LOG_RING_BYTES 256U
#define LOG_RING_LINES 8U
#include "../src/log_ring.h"
#include "../src/json_lite.h"
#include "../src/packed_blob.h"

static int mapped(const void *p) { /* still part of the process? */
  char line[256];
  int hit = 0;
  FILE *f = fopen("/proc/self/maps", "r");
  while(fgets(line, sizeof(line), f)) {
    unsigned long a, b;
    if(sscanf(line, "%lx-%lx", &a, &b) == 2 && (unsigned long)p >= a && (unsigned long)p < b) hit = 1;
  }
  fclose(f);
  return hit;
}

static void *churn(void *seed) {
  unsigned x = (unsigned)(size_t)seed;
  unsigned char *held[40] = {0};
  size_t sizes[40] = {0};
  for(int i = 0; i < 20000; i++) {
    x = x * 1103515245u + 12345u;
    int k = (int)(x >> 8) % 40;
    size_t n = (x >> 4) % 400000 + 1;
    for(size_t at = 0; held[k] && at < sizes[k]; at += 4099) assert(held[k][at] == (unsigned char)k);
    if(x & 64) { held[k] = realloc(held[k], n); assert(held[k]); }
    else { free(held[k]); held[k] = calloc(1, n); assert(held[k] && !held[k][0] && !held[k][n - 1]); }
    memset(held[k], k, n);
    sizes[k] = n;
  }
  for(int k = 0; k < 40; k++) free(held[k]);
  return NULL;
}

static void test_large(void) {
  size_t big = 8U << 20;
  char *p = malloc(big);
  memset(p, 1, big);
  assert(mapped(p + big / 2));
  errno = 77;
  free(p);
  assert(errno == 77 && !mapped(p + big / 2)); /* really given back */

  char *q = strdup("small");
  q = realloc(q, 300000); /* library pointer becomes a mapped one */
  assert(!strcmp(q, "small"));
  q[299999] = 'z';
  q = realloc(q, 900000);
  assert(!strcmp(q, "small") && q[299999] == 'z');
  q = realloc(q, 20); /* and back */
  assert(!strcmp(q, "small"));
  free(q);
  volatile size_t half = (size_t)-1 / 2;
  assert(!calloc(half, 4) && !malloc((size_t)-100));
  void *a = NULL;
  assert(!posix_memalign(&a, 4096, 1 << 20) && !((size_t)a & 4095));
  free(a);
  /* A mapped allocation must honor the same alignment contract as libc. */
  size_t invalid[] = {0, sizeof(void *) / 2, 3 * sizeof(void *)};
  for(size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
    a = &a;
    assert(posix_memalign(&a, invalid[i], big) == EINVAL);
    assert(a == &a);
  }

  /* More live buffers than the table holds: falls back, frees correctly. */
  void *many[400];
  for(int i = 0; i < 400; i++) { many[i] = malloc(140000); assert(many[i]); memset(many[i], i, 140000); }
  for(int i = 0; i < 400; i++) { assert(*(unsigned char *)many[i] == (unsigned char)i); free(many[i]); }

  pthread_t t[4];
  for(size_t i = 0; i < 4; i++) assert(!pthread_create(&t[i], NULL, churn, (void *)(i + 1)));
  for(int i = 0; i < 4; i++) pthread_join(t[i], NULL);
}

static void test_blob(const char *packed_path, const char *plain_path) {
  static unsigned char packed[400000], plain[400000];
  FILE *f = fopen(packed_path, "rb");
  size_t n = fread(packed, 1, sizeof(packed), f);
  fclose(f);
  f = fopen(plain_path, "rb");
  size_t want = fread(plain, 1, sizeof(plain), f);
  fclose(f);
  void *out;
  size_t size;
  assert(!bfpilot_blob_unpack(packed, n, &out, &size));
  assert(size == want && !memcmp(out, plain, want) && !((char *)out)[size]);
  free(out);
  /* Cut off, damaged and empty input fail without a buffer. */
  assert(bfpilot_blob_unpack(packed, n - 100, &out, &size) == -EINVAL && !out);
  assert(bfpilot_blob_unpack(packed, 0, &out, &size) == -EINVAL && !out);
  packed[12] = 0xff;
  assert(bfpilot_blob_unpack(packed, n, &out, &size) == -EINVAL && !out);
}

/* The embedded copy moves to a file, its memory goes, every read is checked. */
BFPILOT_EMBED(bfpilot_cacert, "ca.lzma");

static void test_blob_release(const char *plain_path) {
  size_t size = (size_t)(bfpilot_cacert_end - bfpilot_cacert), got, n;
  char folder[] = "/tmp/bfblobXXXXXX", path[64], moved[64];
  assert(mkdtemp(folder));
  snprintf(path, sizeof(path), "%s/no/helpers.bin", folder);
  assert(!bfpilot_blob_release_all(path)); /* cannot be written: nothing changes */
  void *copy, *out;
  assert(bfpilot_blob_open(bfpilot_cacert, size, &copy) == bfpilot_cacert && !copy);
  snprintf(path, sizeof(path), "%s/helpers.bin", folder);
  snprintf(moved, sizeof(moved), "%s/moved", folder);
  unsigned char *first = malloc(size), *plain = malloc(400000);
  memcpy(first, bfpilot_cacert, size);
  FILE *f = fopen(plain_path, "rb");
  size_t want = fread(plain, 1, 400000, f);
  fclose(f);
  n = bfpilot_blob_release_all(path);
  assert(n > size - 2 * 16384 && n <= size && n % 16384 == 0);
  for(int round = 0; round < 3; round++) {
    const unsigned char *bytes = bfpilot_blob_open(bfpilot_cacert, size, &copy);
    assert(bytes && bytes == copy && !memcmp(bytes, first, size));
    free(copy);
    assert(!bfpilot_blob_unpack(bfpilot_cacert, size, &out, &got) && got == want && !memcmp(out, plain, want));
    free(out);
    if(!round) assert(!rename(path, moved)); /* the open file is still used */
  }
  assert(!bfpilot_blob_open(bfpilot_cacert, size - 1, &copy) && errno == EINVAL);
  /* The open file goes bad, but a good one lies at its path again. */
  f = fopen(moved, "rb");
  unsigned char *all = malloc(size);
  assert(fread(all, 1, size, f) == size);
  fclose(f);
  f = fopen(path, "wb");
  assert(fwrite(all, 1, size, f) == size);
  fclose(f);
  assert(!truncate(moved, 100) && !bfpilot_blob_unpack(bfpilot_cacert, size, &out, &got));
  free(out);
  /* One changed byte is found, and reported as a failure. */
  f = fopen(path, "r+b");
  fseek(f, 5000, SEEK_SET);
  fputc(all[5000] ^ 1, f);
  fclose(f);
  assert(bfpilot_blob_unpack(bfpilot_cacert, size, &out, &got) == -EIO && !out);
  free(all); free(first); free(plain);
  unlink(path); unlink(moved); rmdir(folder);
}

static void test_ring(void) {
  static log_ring_t r;
  char line[300];
  unsigned x = 5;
  for(int i = 0; i < 5000; i++) {
    x = x * 1103515245u + 12345u;
    int pad = (int)(x >> 10) % 70;
    int n = snprintf(line, sizeof(line), "%d %.*s", i, pad,
                     "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz");
    log_ring_add(&r, line, (size_t)n);
    assert(r.count >= 1 && r.count <= LOG_RING_LINES);
    assert(!strcmp(log_ring_line(&r, r.count - 1), line));
    for(size_t k = 0; k < r.count; k++) /* consecutive, undamaged */
      assert(atoi(log_ring_line(&r, k)) == i - (int)(r.count - 1 - k));
    if(i > 20) assert(r.count >= 2);
  }
  memset(line, 'x', sizeof(line));
  size_t before = r.count;
  log_ring_add(&r, line, 256); /* does not fit at all: ignored */
  assert(r.count == before);
  log_ring_add(&r, line, 255); /* fills everything */
  assert(r.count == 1 && strlen(log_ring_line(&r, 0)) == 255);
  log_ring_clear(&r);
  assert(!r.count);
}

static void test_json(void) {
  static const char *const ok[] = {"1", "[]", "{}", "[1,2,3]", "{\"a\":[{},{\"b\":\"x,[{\\\",\"}],\"c\":null}",
                                   "[[[[]]]]", "{\"k\":{\"k\":{\"k\":[true,false]}}}"};
  for(size_t i = 0; i < sizeof(ok) / sizeof(*ok); i++) {
    jl_doc d;
    assert(!jl_parse(&d, ok[i], strlen(ok[i]), 4096));
    jl_free(&d);
  }
  /* The caller's limit still holds. */
  jl_doc d;
  assert(jl_parse(&d, "[1,2,3,4,5]", 11, 4));
  jl_free(&d);
}

int main(int argc, char **argv) {
  assert(argc == 3);
  test_large();
  test_blob(argv[1], argv[2]);
  test_blob_release(argv[2]);
  test_ring();
  test_json();
  puts("memory parts ok");
  return 0;
}
