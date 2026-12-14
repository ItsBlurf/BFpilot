/*
 * BFpilot - one entry point for the 0.5.0 extras routes. See extras_routes.h.
 */
#include "extras_routes.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "extras_util.h"
#include "app_settings.h"
#include "autoload.h"
#include "diag.h"
#include "fullscreen.h"
#include "packages.h"
#include "payloads.h"
#include "processes.h"
#include "settings_system.h"
#include "storage.h"

static int prefix(const char *path, const char *p) { return !strncmp(path, p, strlen(p)); }

/* ---- features the user can turn off ---- */

static struct { atomic_int on, requests; } features[BFPILOT_FEATURES] = {{1, 0}, {1, 0}, {1, 0}, {1, 0}};
static const char *const feature_titles[BFPILOT_FEATURES] = {"Packages", "Payloads", "Storage", "Temperature and fan"};

int bfpilot_feature_on(int feature) { return atomic_load(&features[feature].on); }

int bfpilot_features_script(const http_request_t *req) {
  char text[128] = "window.BFOff = [";
  size_t n = strlen(text);
  for(int i = 0; i < BFPILOT_FEATURES; i++)
    if(!bfpilot_feature_on(i)) n += (size_t)snprintf(text + n, sizeof(text) - n, "'%s',", bfpilot_feature_names[i]);
  char copy[12];
  bfpilot_settings_copy_mode(copy, sizeof(copy));
  snprintf(text + n, sizeof(text) - n, "];\nwindow.BFCopy = '%s';\n", copy);
  return websrv_send_text(req->fd, 200, "application/javascript", text);
}

static int feature_of(const char *p) {
  if(prefix(p, "/api/packages/")) return BFPILOT_PACKAGES;
  if(prefix(p, "/api/payloads/") || prefix(p, "/api/system/")) return BFPILOT_PAYLOADS;
  if(prefix(p, "/api/storage/")) return BFPILOT_STORAGE;
  if(!strcmp(p, "/api/settings/fan") || prefix(p, "/api/settings/fan/")) return BFPILOT_FAN;
  return -1;
}

/* What still needs the feature, or NULL. New requests are already refused. */
static const char *feature_busy(int feature) {
  for(int waited = 0; atomic_load(&features[feature].requests); waited += 20) {
    if(waited >= 3000) return "It is still working. Try again in a moment.";
    usleep(20 * 1000);
  }
  if(feature != BFPILOT_PAYLOADS) return NULL;
  if(bfpilot_payload_download_busy()) return "A payload download is still running. Cancel it first or wait.";
  if(bfpilot_autoload_busy()) return "Autoload is still running. Cancel it first or wait.";
  return NULL;
}

static int feature_request(const http_request_t *req) {
  static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
  char name[16] = "", text[160];
  long long on = ex_arg_int(req, "enabled", -1);
  int feature = 0;
  ex_arg(req, "name", name, sizeof(name));
  while(feature < BFPILOT_FEATURES && strcmp(name, bfpilot_feature_names[feature])) feature++;
  if(feature == BFPILOT_FEATURES || (on != 0 && on != 1)) return ex_send_error(req, 400, "Unknown setting");
  pthread_mutex_lock(&lock);
  int was = atomic_exchange(&features[feature].on, (int)on), status = 0;
  const char *busy = was && !on ? feature_busy(feature) : NULL;
  if(busy) { status = 409; snprintf(text, sizeof(text), "%s", busy); }
  /* The fan must not keep BFpilot's target when nothing looks after it. */
  else if(was && !on && feature == BFPILOT_FAN && bfpilot_settings_fan_release()) {
    status = 502;
    snprintf(text, sizeof(text), "The console's own fan target could not be put back, so this stays on");
  } else if(bfpilot_settings_save_feature(feature, (int)on)) {
    status = 500;
    snprintf(text, sizeof(text), "Could not save the setting");
  }
  if(status) atomic_store(&features[feature].on, was);
  else if(!on && feature == BFPILOT_PACKAGES) bfpilot_packages_forget();
  pthread_mutex_unlock(&lock);
  bfpilot_log("settings: %s %s status=%d", name, on ? "on" : "off", status);
  if(status) return ex_send_error(req, status, text);
  snprintf(text, sizeof(text), "%s is %s", feature_titles[feature], on ? "on" : "off");
  return ex_send_ok(req, text);
}

static int feature_off_reply(const http_request_t *req, int feature) {
  jw_buf b = {0};
  jw_fmt(&b, "{\"ok\":false,\"feature_off\":\"%s\",\"error\":\"%s is turned off in Settings\"}",
         bfpilot_feature_names[feature], feature_titles[feature]);
  return ex_send_json(req, 403, &b);
}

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
  /* Count the request before looking, so turning a feature off waits for it. */
  int feature = feature_of(p);
  if(feature >= 0) {
    atomic_fetch_add(&features[feature].requests, 1);
    if(!bfpilot_feature_on(feature)) {
      atomic_fetch_sub(&features[feature].requests, 1);
      free(body);
      *result = feature_off_reply(req, feature);
      return 1;
    }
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
  if(!handled && ex_is_post(req) && !strcmp(p, "/api/settings/feature")) { *result = feature_request(req); handled = 1; }
  if(!handled) *result = ex_send_error(req, 404, "not found");
  if(feature >= 0) atomic_fetch_sub(&features[feature].requests, 1);
  free(body);
  return 1;
}

void bfpilot_extras_start(void) {
  int on[BFPILOT_FEATURES];
  bfpilot_settings_features(on);
  for(int i = 0; i < BFPILOT_FEATURES; i++) atomic_store(&features[i].on, on[i]);
  if(on[BFPILOT_FAN]) bfpilot_settings_start();
  if(on[BFPILOT_PAYLOADS]) bfpilot_autoload_start();
}
