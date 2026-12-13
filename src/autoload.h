/*
 * BFpilot - Autoload: launch chosen library payloads once per console boot.
 *
 * Config  /data/BFpilot/autoload.json  {"enabled":bool,"entries":[{"name","delay_ms","enabled"}]}
 * State   /data/BFpilot/autoload-state.json  {"boot_sec":N,"boot_usec":N}
 * The boot time (kern.boottime) is written before the first launch, so a
 * BFpilot restart or page reload on the same boot never runs the list again.
 */
#pragma once

#include <stddef.h>

#include "websrv.h"

#define BFPILOT_AUTOLOAD_MAX 16
#define BFPILOT_AUTOLOAD_DELAY_MAX_MS 60000
#define BFPILOT_AUTOLOAD_COUNTDOWN_MS 5000

int bfpilot_autoload_route(const http_request_t *req, const char *body, size_t body_size, int *handled);
/* Called once when the web server is ready. */
void bfpilot_autoload_start(void);
int bfpilot_autoload_busy(void);
