/*
 * BFpilot - the last log lines, packed end to end (MIT).
 *
 * Fixed-width slots needed half a megabyte for lines that average well under
 * 200 bytes. Here each line takes only its own length; the oldest lines make
 * room for new ones. Not locked: diag.c holds its own lock.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef LOG_RING_BYTES
#define LOG_RING_BYTES (96U * 1024U)
#endif
#ifndef LOG_RING_LINES
#define LOG_RING_LINES 512U
#endif

typedef struct {
  uint32_t start[LOG_RING_LINES];
  size_t next;   /* slot for the next line */
  size_t count;
  size_t write;  /* first byte after the newest line */
  char text[LOG_RING_BYTES];
} log_ring_t;

/* i = 0 is the oldest line kept. */
static const char *log_ring_line(const log_ring_t *r, size_t i) {
  return r->text + r->start[(r->next + LOG_RING_LINES - r->count + i) % LOG_RING_LINES];
}

static void log_ring_add(log_ring_t *r, const char *line, size_t size) {
  size_t need = size + 1;
  if(need > LOG_RING_BYTES) return;
  size_t at = r->write;
  size_t oldest = r->count ? r->start[(r->next + LOG_RING_LINES - r->count) % LOG_RING_LINES] : 0;
#define LOG_RING_DROP() do { \
    r->count--; \
    oldest = r->count ? r->start[(r->next + LOG_RING_LINES - r->count) % LOG_RING_LINES] : 0; \
  } while(0)
  if(at + need > LOG_RING_BYTES) {
    /* Start over at the front; lines behind the write position are the oldest. */
    while(r->count && oldest >= at) LOG_RING_DROP();
    at = 0;
  }
  while(r->count && (r->count == LOG_RING_LINES || (oldest >= at && oldest < at + need)))
    LOG_RING_DROP();
#undef LOG_RING_DROP
  memcpy(r->text + at, line, size);
  r->text[at + size] = 0;
  r->start[r->next] = (uint32_t)at;
  r->next = (r->next + 1) % LOG_RING_LINES;
  r->count++;
  r->write = at + need;
}

static void log_ring_clear(log_ring_t *r) {
  r->next = r->count = r->write = 0;
}
