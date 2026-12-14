/*
 * BFpilot - returns large buffers to the console (MIT).
 *
 * The console's C library keeps freed memory for the process: after one 8 MiB
 * copy buffer or a parsed catalog, BFpilot stayed that much bigger until it was
 * restarted. Requests of LARGE_MIN bytes or more therefore get their own pages
 * from mmap and go back with munmap. Smaller requests use the C library as
 * before.
 *
 * The program is linked with --wrap for these functions, so curl, mbedTLS, the
 * archive code, C++ new and the NTFS code all pass through here. A pointer the
 * C library allocated itself (strdup, getcwd) is never in the table and is
 * handed on unchanged.
 */
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

#ifdef __linux__
#include <malloc.h>
#define HAVE_USABLE_SIZE 1
#define PAGE 4096U
#else
size_t malloc_usable_size(void *ptr) __attribute__((weak)); /* optional: see realloc */
#define HAVE_USABLE_SIZE (malloc_usable_size != NULL)
#define PAGE 16384U
#endif

#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

#define LARGE_MIN (128U * 1024U)
#define LARGE_SLOTS 256

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *ptr, size_t size);
void __real_free(void *ptr);
int __real_posix_memalign(void **out, size_t alignment, size_t size);

static struct { void *ptr; size_t size; } large[LARGE_SLOTS];
static int large_high; /* slots at or above this index were never used */
static pthread_mutex_t large_lock = PTHREAD_MUTEX_INITIALIZER;

static void *large_map(size_t size) {
  if(size > SIZE_MAX - PAGE) return NULL;
  size = (size + PAGE - 1) & ~(size_t)(PAGE - 1);
  void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if(ptr == MAP_FAILED) return NULL;
  int slot = -1;
  pthread_mutex_lock(&large_lock);
  for(int i = 0; i < LARGE_SLOTS && slot < 0; i++) if(!large[i].ptr) slot = i;
  if(slot >= 0) {
    large[slot].ptr = ptr;
    large[slot].size = size;
    if(slot >= large_high) large_high = slot + 1;
  }
  pthread_mutex_unlock(&large_lock);
  if(slot >= 0) return ptr;
  munmap(ptr, size);
  return NULL;
}

/* Size of a mapped buffer, or 0 when ptr came from the C library.
 * take removes it from the table. */
static size_t large_find(void *ptr, int take) {
  if(!ptr || ((uintptr_t)ptr & (PAGE - 1))) return 0;
  size_t size = 0;
  pthread_mutex_lock(&large_lock);
  for(int i = 0; i < large_high; i++) {
    if(large[i].ptr != ptr) continue;
    size = large[i].size;
    if(take) large[i].ptr = NULL;
    break;
  }
  pthread_mutex_unlock(&large_lock);
  return size;
}

void *__wrap_malloc(size_t size) {
  void *ptr = size >= LARGE_MIN ? large_map(size) : NULL;
  return ptr ? ptr : __real_malloc(size);
}

void *__wrap_calloc(size_t count, size_t size) {
  /* mmap pages are already zero. */
  if(size && count <= SIZE_MAX / size && count * size >= LARGE_MIN) {
    void *ptr = large_map(count * size);
    if(ptr) return ptr;
  }
  return __real_calloc(count, size);
}

int __wrap_posix_memalign(void **out, size_t alignment, size_t size) {
  if(alignment < sizeof(void *) || (alignment & (alignment - 1))) return EINVAL;
  if(size >= LARGE_MIN && alignment <= PAGE) {
    void *ptr = large_map(size);
    if(ptr) { *out = ptr; return 0; }
  }
  return __real_posix_memalign(out, alignment, size);
}

void __wrap_free(void *ptr) {
  int saved = errno;
  size_t size = large_find(ptr, 1);
  if(size) munmap(ptr, size);
  else __real_free(ptr);
  errno = saved;
}

void *__wrap_realloc(void *ptr, size_t size) {
  if(!ptr) return __wrap_malloc(size);
  size_t old = large_find(ptr, 0);
  if(!old && size < LARGE_MIN) return __real_realloc(ptr, size);
  if(!size) { __wrap_free(ptr); return NULL; }
  /* Still fits and wastes less than half: keep it. */
  if(old && size <= old && size > old / 2) return ptr;
  if(!old && !HAVE_USABLE_SIZE) return __real_realloc(ptr, size); /* old size unknown: stay in the heap */
  size_t used = old ? old : malloc_usable_size(ptr);
  void *next = __wrap_malloc(size);
  if(!next) return old && size <= old ? ptr : NULL;
  memcpy(next, ptr, used < size ? used : size);
  __wrap_free(ptr);
  return next;
}
