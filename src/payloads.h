/*
 * BFpilot - Payloads section: library, GitHub releases, catalogs, downloads,
 * launch and update checks. Routes live under /api/payloads/.
 */
#pragma once

#include <stddef.h>

#include "websrv.h"

#define BFPILOT_PAYLOAD_DIR "/data/BFpilot/payloads"

/* body: the request body (NUL-terminated, may be NULL). */
int bfpilot_payloads_route(const http_request_t *req, const char *body, size_t body_size, int *handled);

/* Launch a library file by name (used by autoload). 0 or negative errno. */
int bfpilot_payloads_launch(const char *name);
/* 1 when the library holds this file. */
int bfpilot_payloads_exists(const char *name);
int bfpilot_payload_download_busy(void);
