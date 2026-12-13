/*
 * BFpilot - one entry point for the 0.5.0 extras routes. See extras_routes.h.
 */
#include "extras_routes.h"

#include <stdlib.h>
#include <string.h>

#include "extras_util.h"
#include "app_settings.h"
#include "autoload.h"
#include "fullscreen.h"
#include "packages.h"
#include "payloads.h"
#include "processes.h"
#include "settings_system.h"
#include "storage.h"

static int prefix(const char *path, const char *p) { return !strncmp(path, p, strlen(p)); }

int bfpilot_extras_route(const http_request_t *req, const char *initial_body,
                         size_t initial_size, size_t content_size, int *result) {
  const char *p = req->path;
  if(!prefix(p, "/api/payloads/") && !prefix(p, "/api/system/") && !prefix(p, "/api/packages/") &&
     !prefix(p, "/api/storage/") && !prefix(p, "/api/settings/"))
    return 0;
  if(strcmp(req->method, "GET") && strcmp(req->method, "POST")) {
    *result = ex_send_error(req, 405, "method not allowed");
    return 1;
  }
  /* Arguments come from the query string; settings that are lists arrive as
   * a small JSON body. The body is always read so the connection stays in step. */
  char *body = NULL;
  if(content_size) {
    int rc = ex_read_body(req, initial_body, initial_size, content_size, 64 * 1024, &body);
    if(rc) { free(body); *result = ex_send_error(req, 413, "Request body is too large"); return 1; }
  }
  int handled = 0;
  *result = bfpilot_payloads_route(req, body, content_size, &handled);
  if(!handled) *result = bfpilot_autoload_route(req, body, content_size, &handled);
  if(!handled) *result = bfpilot_processes_route(req, &handled);
  if(!handled) *result = bfpilot_packages_route(req, &handled);
  if(!handled) *result = bfpilot_storage_route(req, &handled);
  if(!handled) *result = bfpilot_settings_route(req, &handled);
  if(!handled) *result = bfpilot_app_settings_route(req, &handled);
  if(!handled) *result = bfpilot_fullscreen_route(req, &handled);
  if(!handled) *result = ex_send_error(req, 404, "not found");
  free(body);
  return 1;
}

void bfpilot_extras_start(void) {
  bfpilot_settings_start();
  bfpilot_autoload_start();
}
