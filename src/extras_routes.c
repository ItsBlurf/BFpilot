/*
 * BFpilot - one entry point for the 0.5.0 extras routes. See extras_routes.h.
 */
#include "extras_routes.h"

#include <stdlib.h>
#include <string.h>

#include "extras_util.h"
#include "payloads.h"
#include "processes.h"

static int prefix(const char *path, const char *p) { return !strncmp(path, p, strlen(p)); }

int bfpilot_extras_route(const http_request_t *req, const char *initial_body,
                         size_t initial_size, size_t content_size, int *result) {
  const char *p = req->path;
  if(!prefix(p, "/api/payloads/") && !prefix(p, "/api/system/")) return 0;
  if(strcmp(req->method, "GET") && strcmp(req->method, "POST")) {
    *result = ex_send_error(req, 405, "method not allowed");
    return 1;
  }
  /* Extras take their arguments from the query string; any body is read and
   * dropped so the connection stays in step. */
  if(content_size) {
    char *body = NULL;
    int rc = ex_read_body(req, initial_body, initial_size, content_size, 64 * 1024, &body);
    free(body);
    if(rc) { *result = ex_send_error(req, 413, "Request body is not accepted here"); return 1; }
  }
  int handled = 0;
  *result = bfpilot_payloads_route(req, NULL, 0, 0, &handled);
  if(handled) return 1;
  *result = bfpilot_processes_route(req, &handled);
  if(handled) return 1;
  *result = ex_send_error(req, 404, "not found");
  return 1;
}

void bfpilot_extras_start(void) {}
