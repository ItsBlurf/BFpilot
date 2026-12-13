/*
 * Launch local/SMB .elf / .bin / .js payloads through elfldr (127.0.0.1:9021).
 */

#pragma once

#include <stddef.h>

#include "websrv.h"

#ifndef BFPILOT_ELFLDR_PORT
#define BFPILOT_ELFLDR_PORT 9021
#endif

/* Stream path to elfldr. Returns 0 on success. */
int bfpilot_launch_payload_path(const char *path);

/* Stream a helper ELF embedded with packed_blob.h. It is unpacked only while
 * it is being sent. */
int bfpilot_launch_packed_payload(const unsigned char *packed, size_t packed_size,
                                  const char *label);

/* Call once before the process ends: refuses new launches and waits for one
 * being sent, so the loader never gets half a program. Returns 0, or
 * -ETIMEDOUT when the source or the loader is stuck. */
int bfpilot_launch_finish_for_exit(int wait_ms);

/* HTTP: GET /api/fs/launch?path=... */
int bfpilot_launch_request(const http_request_t *req);
