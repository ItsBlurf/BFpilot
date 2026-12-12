/*
 * BFpilot - one entry point for the 0.5.0 extras routes.
 */
#pragma once

#include <stddef.h>

#include "websrv.h"

/* Returns 1 when the request belonged to an extras route (*result set). */
int bfpilot_extras_route(const http_request_t *req, const char *initial_body,
                         size_t initial_size, size_t content_size, int *result);
/* Start background parts (autoload, fan guard) once the server is ready. */
void bfpilot_extras_start(void);
