/*
 * BFpilot - Payloads section: library, GitHub releases, catalogs, downloads,
 * launch and update checks. Routes live under /api/payloads/.
 */
#pragma once

#include <stddef.h>

#include "websrv.h"

#define BFPILOT_PAYLOAD_DIR "/data/BFpilot/payloads"

int bfpilot_payloads_route(const http_request_t *req, const char *initial_body,
                           size_t initial_size, size_t content_size, int *handled);

/* Launch a library file by name (used by autoload). 0 or negative errno. */
int bfpilot_payloads_launch(const char *name);
/* 1 when the library holds this file. */
int bfpilot_payloads_exists(const char *name);
