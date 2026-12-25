#pragma once

#include "pkg_file.h"
#include "pkg_install.h"

#define BFPILOT_PKG_PATH_CAPACITY 1024U

typedef enum bfpilot_pkg_item_state {
  BFPILOT_PKG_ITEM_PENDING,
  BFPILOT_PKG_ITEM_SUBMITTING,
  BFPILOT_PKG_ITEM_ACCEPTED,
  BFPILOT_PKG_ITEM_REJECTED,
  BFPILOT_PKG_ITEM_UNCONFIRMED,
  BFPILOT_PKG_ITEM_UNATTEMPTED
} bfpilot_pkg_item_state_t;

typedef struct bfpilot_pkg_item {
  char path[BFPILOT_PKG_PATH_CAPACITY];
  bfpilot_pkg_file_info_t info;
  bfpilot_pkg_item_state_t state;
  int32_t result;
} bfpilot_pkg_item_t;

typedef struct bfpilot_pkg_queue {
  char id[BFPILOT_PKG_QUEUE_ID_CAPACITY];
  size_t count;
  size_t journal_size;
  size_t capacity;
  bfpilot_pkg_item_t *items; /* grows with the queue; an empty queue has none */
} bfpilot_pkg_queue_t;

/* Callers serialize store operations and hold the directory's ownership lock. */
int bfpilot_pkg_queue_open(const char *path, int *directory, int *lock);
int bfpilot_pkg_queue_load(int directory, bfpilot_pkg_queue_t *queue);
/* Moves an unreadable journal out of the way and keeps it for inspection. */
int bfpilot_pkg_queue_set_aside(int directory);
int bfpilot_pkg_queue_add(int directory, bfpilot_pkg_queue_t *queue,
                           const bfpilot_pkg_item_t *items, size_t count,
                           int replace);
int bfpilot_pkg_queue_record(int directory, bfpilot_pkg_queue_t *queue,
                              size_t index, bfpilot_pkg_item_state_t state,
                              int32_t result);
