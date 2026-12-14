/*
 * BFpilot - unpacks embedded files. See packed_blob.h (MIT).
 * The decoder is Igor Pavlov's public-domain LZMA SDK, which the archive
 * code already carries.
 */
#include "packed_blob.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __PROSPERO__
#include <elf.h>
#endif

#include "../third_party/unrar-ps5/lzma2601/C/LzmaDec.h"
#include "../third_party/unrar-ps5/lzma2601/C/Sha256.h"

#define BLOB_HEADER 17U
#define BLOB_MAX (64U * 1024U * 1024U)

/* A part left out of this build has no address. */
#define EMBEDDED(NAME) extern const unsigned char NAME[] __attribute__((weak)), NAME##_end[] __attribute__((weak))
EMBEDDED(bfpilot_full_archive_elf);
EMBEDDED(bfpilot_pkg_source_elf);
EMBEDDED(bfpilot_pkg_worker_elf);
EMBEDDED(bfpilot_cacert);
EMBEDDED(bfpilot_pic1_png);

#define PAGE ((uintptr_t)16384)

static struct stored {
  const unsigned char *data;
  size_t size;
  off_t at;
  int released;
  unsigned char sha[SHA256_DIGEST_SIZE];
} stored[] = {
  {.data = bfpilot_full_archive_elf}, {.data = bfpilot_pkg_source_elf}, {.data = bfpilot_pkg_worker_elf},
  {.data = bfpilot_cacert}, {.data = bfpilot_pic1_png},
};
static const unsigned char *const stored_end[] = {
  bfpilot_full_archive_elf_end, bfpilot_pkg_source_elf_end, bfpilot_pkg_worker_elf_end,
  bfpilot_cacert_end, bfpilot_pic1_png_end,
};
#define STORED (sizeof(stored) / sizeof(stored[0]))
static pthread_mutex_t store_lock = PTHREAD_MUTEX_INITIALIZER;
static char store_path[256];
static int store_fd = -1;

static void digest(const void *data, size_t size, unsigned char out[SHA256_DIGEST_SIZE]) {
  CSha256 hash;
  Sha256_Init(&hash);
  Sha256_Update(&hash, data, size);
  Sha256_Final(&hash, out);
}

static int read_stored(const struct stored *s, unsigned char *out) {
  for(size_t n = 0; n < s->size;) {
    ssize_t got = pread(store_fd, out + n, s->size - n, s->at + (off_t)n);
    if(got < 0 && errno == EINTR) continue;
    if(got <= 0) return got ? -errno : -EIO;
    n += (size_t)got;
  }
  unsigned char sha[SHA256_DIGEST_SIZE];
  digest(out, s->size, sha);
  return memcmp(sha, s->sha, sizeof(sha)) ? -EIO : 0;
}

/* Swaps the whole pages between two addresses for an empty, unreadable area. */
static size_t release_pages(const void *from, const void *to) {
  uintptr_t start = ((uintptr_t)from + PAGE - 1) & ~(PAGE - 1), end = (uintptr_t)to & ~(PAGE - 1);
  if(start >= end) return 0;
  void *p = mmap((void *)start, end - start, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  return p == (void *)start ? end - start : 0;
}

/* The list of addresses the start code filled in; nothing reads it again. */
static size_t release_relocations(void) {
#ifdef __PROSPERO__
  extern const unsigned char __image_start[] __attribute__((visibility("hidden")));
  extern const Elf64_Dyn _DYNAMIC[] __attribute__((visibility("hidden")));
  size_t at = 0, size = 0;
  for(const Elf64_Dyn *d = _DYNAMIC; d->d_tag != DT_NULL; d++) {
    if(d->d_tag == DT_RELA) at = d->d_un.d_ptr;
    if(d->d_tag == DT_RELASZ) size = d->d_un.d_val;
  }
  return at ? release_pages(__image_start + at, __image_start + at + size) : 0;
#else
  return 0;
#endif
}

size_t bfpilot_blob_release_all(const char *path) {
  size_t freed = release_relocations();
  int rc = 0;
  off_t at = 0;
  snprintf(store_path, sizeof(store_path), "%s", path);
  if(unlink(path) && errno != ENOENT) rc = -errno;
  if(!rc) store_fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if(!rc && store_fd < 0) rc = -errno;
  unsigned char *check = NULL;
  for(size_t i = 0; !rc && i < STORED; i++) {
    struct stored *s = &stored[i];
    s->size = s->data ? (size_t)(stored_end[i] - s->data) : 0;
    if(s->size < 2 * PAGE) continue;
    s->at = at;
    digest(s->data, s->size, s->sha);
    for(size_t n = 0; !rc && n < s->size;) {
      ssize_t put = pwrite(store_fd, s->data + n, s->size - n, at + (off_t)n);
      if(put < 0 && errno == EINTR) continue;
      if(put <= 0) rc = put ? -errno : -EIO;
      else n += (size_t)put;
    }
    at += (off_t)s->size;
    check = rc ? NULL : malloc(s->size);
    if(!rc) rc = check ? read_stored(s, check) : -ENOMEM;
    free(check);
    if(rc) break;
    size_t gone = release_pages(s->data, s->data + s->size);
    s->released = gone != 0;
    freed += gone;
  }
  return freed;
}

const unsigned char *bfpilot_blob_open(const unsigned char *data, size_t size, void **copy) {
  *copy = NULL;
  const struct stored *s = NULL;
  for(size_t i = 0; i < STORED; i++) if(stored[i].released && stored[i].data == data) s = &stored[i];
  if(!s) return data;
  if(size != s->size) { errno = EINVAL; return NULL; }
  unsigned char *bytes = malloc(size);
  if(!bytes) { errno = ENOMEM; return NULL; }
  pthread_mutex_lock(&store_lock);
  int rc = read_stored(s, bytes);
  if(rc) {
    /* The descriptor may have gone stale, for example in rest mode. */
    int fd = open(store_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if(fd >= 0) {
      close(store_fd);
      store_fd = fd;
      rc = read_stored(s, bytes);
    }
  }
  pthread_mutex_unlock(&store_lock);
  if(rc) {
    free(bytes);
    errno = -rc;
    return NULL;
  }
  *copy = bytes;
  return bytes;
}

static void *blob_alloc(ISzAllocPtr p, size_t size) { (void)p; return malloc(size); }
static void blob_free(ISzAllocPtr p, void *address) { (void)p; free(address); }

static int unpack(const unsigned char *packed, size_t packed_size, void **out, size_t *out_size) {
  static const ISzAlloc alloc = {blob_alloc, blob_free};
  if(packed_size < BLOB_HEADER || memcmp(packed, "BFLZ", 4)) return -EINVAL;
  uint64_t size = 0;
  for(int i = 7; i >= 0; i--) size = size << 8 | packed[9 + i];
  if(!size || size > BLOB_MAX) return -EINVAL;
  unsigned char *data = malloc((size_t)size + 1);
  if(!data) return -ENOMEM;
  SizeT done = (SizeT)size, used = (SizeT)(packed_size - BLOB_HEADER);
  ELzmaStatus status;
  SRes rc = LzmaDecode(data, &done, packed + BLOB_HEADER, &used, packed + 4,
                       LZMA_PROPS_SIZE, LZMA_FINISH_END, &status, &alloc);
  if(rc != SZ_OK || done != size) {
    free(data);
    return rc == SZ_ERROR_MEM ? -ENOMEM : -EINVAL;
  }
  data[size] = 0;
  *out = data;
  *out_size = (size_t)size;
  return 0;
}

int bfpilot_blob_unpack(const unsigned char *packed, size_t packed_size,
                        void **out, size_t *out_size) {
  *out = NULL;
  *out_size = 0;
  void *copy;
  const unsigned char *bytes = bfpilot_blob_open(packed, packed_size, &copy);
  if(!bytes) return errno == ENOMEM ? -ENOMEM : -EIO;
  int rc = unpack(bytes, packed_size, out, out_size);
  free(copy);
  return rc;
}
