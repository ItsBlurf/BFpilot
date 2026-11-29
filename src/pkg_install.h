/* Integrated asynchronous PKG submission. */

#pragma once

#include <stddef.h>

#include "websrv.h"

#define BFPILOT_PKG_MAX_PATHS 2048U
#define BFPILOT_PKG_QUEUE_ID_CAPACITY 33U

typedef struct bfpilot_pkg_admission {
  char id[BFPILOT_PKG_QUEUE_ID_CAPACITY];
  size_t added;
  size_t count;
} bfpilot_pkg_admission_t;

int bfpilot_pkg_install_start(const char *const *paths, size_t path_count,
                              const char *retry_ack, bfpilot_pkg_admission_t *,
                              char *error, size_t error_size);
int bfpilot_pkg_status_request(const http_request_t *req);
int bfpilot_pkg_results_request(const http_request_t *req);
int bfpilot_pkg_is_busy(void);
