/* Host test for src/write_pipe.inc: order, errors, giving up. */
#define BFPILOT_ENABLE_NET_READ 1 /* write_pipe_add is for network copies */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void *alloc_aligned_io_buffer(size_t size, int *aligned) {
  (void)aligned;
  return malloc(size);
}
#include "../src/write_pipe.inc"

struct sink { unsigned char *data; size_t used, fail_at; int calls, slow; };
static int take(void *context, const unsigned char *data, size_t size) {
  struct sink *sink = context;
  sink->calls++;
  if(sink->slow) usleep(2000);
  if(sink->fail_at && sink->used + size > sink->fail_at) return -ENOSPC;
  memcpy(sink->data + sink->used, data, size);
  sink->used += size;
  return 0;
}

int main(void) {
  size_t total = 33U * 1024 * 1024 + 12345;
  unsigned char *from = malloc(total);
  struct sink sink = {.data = malloc(total)};
  for(size_t i = 0; i < total; i++) from[i] = (unsigned char)(i * 2654435761U >> 13);

  for(int round = 0; round < 6; round++) {
    sink.used = 0; sink.calls = 0; sink.slow = round & 1;
    size_t limit = round < 2 ? total : round < 4 ? WRITE_PIPE_BLOCK * 3 : 1;
    struct write_pipe *pipe = write_pipe_open(take, &sink);
    assert(pipe);
    size_t step = 1;
    for(size_t at = 0; at < limit; step = step * 7 % 900001 + 1) {
      size_t part = limit - at < step ? limit - at : step;
      assert(write_pipe_add(pipe, from + at, part) == 0);
      at += part;
    }
    assert(write_pipe_close(pipe, 0) == 0);
    assert(sink.used == limit && !memcmp(from, sink.data, limit));
  }
  struct write_pipe *pipe = write_pipe_open(take, &sink);
  sink.used = 0; sink.calls = 0;
  assert(write_pipe_close(pipe, 0) == 0 && sink.calls == 0); /* nothing added */

  for(int round = 0; round < 50; round++) { /* a full drive is reported once, without a hang */
    sink.used = 0; sink.slow = round & 1;
    sink.fail_at = WRITE_PIPE_BLOCK * (size_t)(round % 5) + 1;
    pipe = write_pipe_open(take, &sink);
    int added = write_pipe_add(pipe, from, total);
    assert(added == -1 && write_pipe_close(pipe, round % 3 == 0) == -ENOSPC);
  }
  /* The last part fails: only closing can tell. */
  sink.used = 0; sink.fail_at = 10; sink.slow = 0;
  pipe = write_pipe_open(take, &sink);
  assert(write_pipe_add(pipe, from, 100) == 0 && write_pipe_close(pipe, 0) == -ENOSPC);
  /* Giving up drops what is left. */
  sink.used = 0; sink.fail_at = 0; sink.calls = 0;
  pipe = write_pipe_open(take, &sink);
  assert(write_pipe_add(pipe, from, 100) == 0 && write_pipe_close(pipe, 1) == 0 && sink.calls == 0);
  free(from); free(sink.data);
  puts("write pipe: order, errors and giving up passed");
  return 0;
}
