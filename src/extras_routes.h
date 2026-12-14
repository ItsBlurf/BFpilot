/*
 * BFpilot - one entry point for the 0.5.0 extras routes.
 */
#pragma once

#include <stddef.h>

#include "websrv.h"

/* Returns 1 when the request belonged to an extras route (*result set). */
int bfpilot_extras_route(const http_request_t *req, const char *initial_body,
                         size_t initial_size, size_t content_size, int *result);
/* A feature the user turned off answers nothing and runs nothing.
 * POST /api/settings/feature?name=packages&enabled=0 changes it at once. */
int bfpilot_feature_on(int feature);
/* GET /features.js: the page knows what is off before it shows its tabs. */
int bfpilot_features_script(const http_request_t *req);
/* Reads the switches, then starts background parts (autoload, fan guard).
 * Call when the server is ready, before it answers requests. */
void bfpilot_extras_start(void);
