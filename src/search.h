/*
 * BFpilot - indexed filename/path search.
 */

#pragma once

#include "websrv.h"

int bfpilot_search_request(const http_request_t *req, const char *url);
void bfpilot_search_mark_stale(const char *reason);
void bfpilot_search_shutdown(void);

/* Storage: GET /api/storage/largest?root=&kind=files|folders&type=&limit= */
int bfpilot_search_largest_request(const http_request_t *req);
/* Copies up to max paths of indexed .pkg files into a malloc'd array of
 * malloc'd strings (free each and the array). Reads the saved
 * index when needed but never builds one. Returns the count. */
size_t bfpilot_search_pkg_paths(char ***out, size_t max);
