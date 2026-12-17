/*
 * BFpilot - Settings: fan target and temperatures. See settings_system.h.
 * Written for BFpilot (MIT). Device facts (path, ioctls, object layout) from
 * drakmor's fan_target reference; no code was copied.
 *
 * Every write is read-modify-write-readback on an object read immediately
 * before: BFpilot never sends a constructed or zeroed object.
 */
#include "settings_system.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app_settings.h"
#include "diag.h"
#include "extras_routes.h"
#include "extras_util.h"
#include "github_dns.h"
#include "notify.h"
#include "paths.h"
#include "platform.h"

#define FAN_PATH BFPILOT_DATA_DIR "/fan.json"
#define FAN_STATE_PATH BFPILOT_DATA_DIR "/fan-state.json"

typedef struct { int enabled, target, apply_at_start; } fan_config_t;

static pthread_mutex_t fan_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
  int stock;          /* 0 until known */
  int guard_running;
  atomic_int guard_stop;
  int target;
  char state[16];     /* off guarding stopped conflict failed */
  char message[160];
  unsigned reapplied;
} fan = {.state = "off"};

static int config_load(fan_config_t *c) {
  memset(c, 0, sizeof(*c));
  char *text = NULL;
  size_t size = 0;
  int rc = ex_read_file(FAN_PATH, 4096, &text, &size);
  if(rc) return rc == -ENOENT ? 0 : rc;
  jl_doc d;
  if(!jl_parse(&d, text, size, 32)) {
    const jl_node *r = jl_root(&d);
    c->enabled = jl_get_bool(&d, r, "enabled", 0);
    long long target = jl_get_int64(&d, r, "target", 0);
    c->target = target >= BFPILOT_FAN_MIN_C && target <= BFPILOT_FAN_MAX_C ? (int)target : 0;
    c->apply_at_start = jl_get_bool(&d, r, "apply_at_start", 0);
  } else rc = -EINVAL;
  jl_free(&d);
  free(text);
  return rc;
}

static int config_save(const fan_config_t *c) {
  jw_buf b = {0};
  jw_fmt(&b, "{\"enabled\":%s,\"target\":%d,\"apply_at_start\":%s}", c->enabled ? "true" : "false", c->target,
         c->apply_at_start ? "true" : "false");
  int rc = ex_write_json_atomic(FAN_PATH, &b);
  jw_free(&b);
  return rc;
}

/* Stock for this boot: from fan-state.json when it was recorded this boot,
 * otherwise the current value (which nothing from BFpilot has changed yet). */
static int stock_known(void) {
  if(fan.stock) return fan.stock;
  int64_t sec = 0, usec = 0;
  if(bfpilot_platform_boot_time(&sec, &usec)) return 0;
  char *text = NULL;
  size_t size = 0;
  if(!ex_read_file(FAN_STATE_PATH, 4096, &text, &size)) {
    jl_doc d;
    if(!jl_parse(&d, text, size, 16)) {
      long long boot = jl_get_int64(&d, jl_root(&d), "boot_sec", -1);
      long long stock = jl_get_int64(&d, jl_root(&d), "stock", 0);
      if(boot >= 0 && boot - sec <= 2 && sec - boot <= 2 && stock >= BFPILOT_FAN_MIN_C && stock <= BFPILOT_FAN_MAX_C)
        fan.stock = (int)stock;
    }
    jl_free(&d);
    free(text);
    if(fan.stock) return fan.stock;
  }
  uint8_t obj[BFPILOT_FAN_OBJECT_SIZE];
  if(bfpilot_platform_fan_get(obj)) return 0;
  int value = obj[BFPILOT_FAN_TARGET_BYTE];
  if(value < BFPILOT_FAN_MIN_C || value > BFPILOT_FAN_MAX_C) return 0;
  jw_buf b = {0};
  jw_fmt(&b, "{\"boot_sec\":%lld,\"stock\":%d}", (long long)sec, value);
  int rc = ex_write_json_atomic(FAN_STATE_PATH, &b);
  jw_free(&b);
  /* Without this record a restarted BFpilot would take a changed target for
   * the console's own, so the fan stays untouched. */
  if(rc) { bfpilot_log("fan: cannot record the stock target (%d)", rc); return 0; }
  fan.stock = value;
  bfpilot_log("fan: stock target this boot %d C", value);
  return fan.stock;
}

/* Read, change byte 5, write the whole object, read back. Caller holds fan_lock. */
static int fan_apply(int target, int *readback, int expected) {
  if(target < BFPILOT_FAN_MIN_C || target > BFPILOT_FAN_MAX_C) return -EINVAL;
  uint8_t obj[BFPILOT_FAN_OBJECT_SIZE];
  int rc = bfpilot_platform_fan_get(obj);
  if(rc) return rc;
  /* Recheck the fresh value before an automatic write. Never overwrite
   * a different target chosen by another application between reads. */
  if(obj[BFPILOT_FAN_TARGET_BYTE] == target) { if(readback) *readback = target; return 0; }
  if(expected && obj[BFPILOT_FAN_TARGET_BYTE] != expected) return -EAGAIN;
  obj[BFPILOT_FAN_TARGET_BYTE] = (uint8_t)target;
  rc = bfpilot_platform_fan_set(obj);
  if(rc) return rc;
  rc = bfpilot_platform_fan_get(obj);
  if(rc) return rc;
  if(readback) *readback = obj[BFPILOT_FAN_TARGET_BYTE];
  return obj[BFPILOT_FAN_TARGET_BYTE] == target ? 0 : -EIO;
}

static void guard_state(const char *state, const char *message) {
  snprintf(fan.state, sizeof(fan.state), "%s", state);
  snprintf(fan.message, sizeof(fan.message), "%s", message);
}

static void *guard_thread(void *arg) {
  (void)arg;
  int conflicts = 0, failures = 0;
  for(;;) {
    for(int waited = 0; waited < BFPILOT_FAN_GUARD_MS && !fan.guard_stop; waited += 100) usleep(100 * 1000);
    pthread_mutex_lock(&fan_lock);
    if(fan.guard_stop) break;
    uint8_t obj[BFPILOT_FAN_OBJECT_SIZE];
    int rc = bfpilot_platform_fan_get(obj);
    if(rc) {
      if(++failures >= BFPILOT_FAN_FAILURE_POLLS) {
        guard_state("failed", "The fan device stopped answering; BFpilot stopped writing");
        bfpilot_notify("BFpilot", "Fan target: the device stopped answering. BFpilot stopped writing.");
        break;
      }
      pthread_mutex_unlock(&fan_lock);
      continue;
    }
    int value = obj[BFPILOT_FAN_TARGET_BYTE];
    if(value == fan.target) { failures = 0; conflicts = 0; pthread_mutex_unlock(&fan_lock); continue; }
    if(value != fan.stock) {
      /* Neither ours nor stock: something else is setting it. */
      if(++conflicts >= BFPILOT_FAN_CONFLICT_POLLS) {
        guard_state("conflict", "Another tool keeps changing the fan target; BFpilot stopped");
        bfpilot_notify("BFpilot", "Fan target: another tool is changing it. BFpilot stopped.");
        bfpilot_log("fan: conflict, value %d", value);
        break;
      }
      pthread_mutex_unlock(&fan_lock);
      continue;
    }
    conflicts = 0;
    /* The system put stock back (game/home switch): re-apply on the fresh object. */
    int readback = 0;
    rc = fan_apply(fan.target, &readback, fan.stock);
    if(rc) {
      if(++failures >= BFPILOT_FAN_FAILURE_POLLS) {
        guard_state("failed", "The fan target could not be set; BFpilot stopped writing");
        bfpilot_notify("BFpilot", "Fan target could not be set. BFpilot stopped writing.");
        break;
      }
    } else {
      failures = 0;
      fan.reapplied++;
    }
    pthread_mutex_unlock(&fan_lock);
  }
  fan.guard_running = 0;
  if(fan.guard_stop && !strcmp(fan.state, "guarding")) guard_state("stopped", "");
  bfpilot_log("fan: guard ended (%s)", fan.state);
  pthread_mutex_unlock(&fan_lock);
  return NULL;
}

/* Caller holds fan_lock. */
static int guard_start(int target) {
  fan.target = target;
  fan.guard_stop = 0;
  guard_state("guarding", "");
  if(fan.guard_running) return 0;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&attr, 64 * 1024);
  pthread_t t;
  int rc = pthread_create(&t, &attr, guard_thread, NULL);
  pthread_attr_destroy(&attr);
  if(!rc) {
    fan.guard_running = 1;
    bfpilot_log("fan: guard started, target %d C", target);
  }
  else guard_state("failed", "Could not start the fan guard");
  return -rc;
}

static void guard_stop_locked(void) {
  fan.guard_stop = 1;
  guard_state("off", "");
}

void bfpilot_settings_start(void) {
  fan_config_t c;
  /* The fan device is not touched at all unless the user turned this on. */
  if(config_load(&c) || !c.enabled || !c.apply_at_start) return;
  pthread_mutex_lock(&fan_lock);
  int stock = stock_known();
  if(stock && c.target >= BFPILOT_FAN_MIN_C && c.target <= stock) {
    int readback = 0;
    int rc = fan_apply(c.target, &readback, stock);
    bfpilot_log("fan: apply at start %d C rc=%d readback=%d", c.target, rc, readback);
    if(!rc) guard_start(c.target);
    else guard_state("failed", "The saved fan target could not be applied at start");
  }
  pthread_mutex_unlock(&fan_lock);
}

int bfpilot_settings_fan_release(void) {
  fan_config_t c;
  pthread_mutex_lock(&fan_lock);
  int rc = config_load(&c);
  /* Never used: the fan device is not touched. */
  if(!rc && !c.target && !fan.guard_running) { pthread_mutex_unlock(&fan_lock); return 0; }
  int ours = fan.guard_running && !fan.guard_stop ? fan.target : c.target;
  uint8_t obj[BFPILOT_FAN_OBJECT_SIZE];
  int stock = stock_known();
  rc = stock ? bfpilot_platform_fan_get(obj) : -ENODEV;
  /* A target set by another tool is not BFpilot's to change. */
  if(!rc && obj[BFPILOT_FAN_TARGET_BYTE] == ours && ours != stock) rc = fan_apply(stock, NULL, ours);
  if(!rc && c.enabled) { c.enabled = 0; rc = config_save(&c); }
  if(!rc) guard_stop_locked();
  pthread_mutex_unlock(&fan_lock);
  bfpilot_log("fan: released, stock %d rc=%d", stock, rc);
  return rc;
}

static int system_request(const http_request_t *req) {
  jw_buf b = {0};
  int on = bfpilot_feature_on(BFPILOT_FAN); /* off: no sensor and no fan access */
  pthread_mutex_lock(&fan_lock);
  int stock = on ? stock_known() : 0;
  uint8_t obj[BFPILOT_FAN_OBJECT_SIZE];
  int fan_rc = on ? bfpilot_platform_fan_get(obj) : -ENODEV;
  unsigned duty = 0;
  int duty_rc = on ? bfpilot_platform_fan_duty(&duty) : -ENODEV;
  fan_config_t c;
  int cfg_rc = config_load(&c);
  jw_fmt(&b, "{\"ok\":true,\"fan\":{\"on\":%s,\"supported\":%s,\"target\":%d,\"stock\":%d,\"min\":%d,\"duty_pct\":%d,"
         "\"enabled\":%s,\"saved_target\":%d,\"apply_at_start\":%s,\"config_ok\":%s,\"guard\":",
         on ? "true" : "false", fan_rc ? "false" : "true", fan_rc ? 0 : obj[BFPILOT_FAN_TARGET_BYTE], stock, BFPILOT_FAN_MIN_C,
         duty_rc ? -1 : (int)((duty * 100 + 512) / 1024), c.enabled ? "true" : "false", c.target,
         c.apply_at_start ? "true" : "false", cfg_rc ? "false" : "true");
  jw_str(&b, fan.state);
  jw_raw(&b, ",\"message\":");
  jw_str(&b, fan.message);
  jw_fmt(&b, ",\"reapplied\":%u}", fan.reapplied);
  pthread_mutex_unlock(&fan_lock);
  int cpu = 0;
  int cpu_rc = on ? bfpilot_platform_cpu_temp(&cpu) : -ENODEV;
  int gpu = 0;
  int gpu_rc = on ? bfpilot_platform_soc_temp(BFPILOT_SOC_SENSOR_GPU, &gpu) : -ENODEV;
  jw_fmt(&b, ",\"temps\":{\"cpu\":%d,\"gpu\":%d", cpu_rc ? -1 : cpu, gpu_rc ? -1 : gpu);
#ifdef BFPILOT_ENABLE_HTTPS
  char last[160];
  bfpilot_github_dns_last(last, sizeof(last));
  jw_fmt(&b, "},\"github_dns\":{\"enabled\":%s,\"servers\":[\"1.1.1.1\",\"8.8.8.8\"],\"last\":",
         bfpilot_github_dns_enabled() ? "true" : "false");
  jw_str(&b, last);
#endif
  jw_raw(&b, "}}");
  return ex_send_json(req, 200, &b);
}

static int fan_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
  long long target = ex_arg_int(req, "target", 0);
  int enabled = ex_arg_int(req, "enabled", 1) != 0;
  int at_start = ex_arg_int(req, "apply_at_start", 0) != 0;
  pthread_mutex_lock(&fan_lock);
  int stock = stock_known();
  char msg[160];
  int status = 200;
  if(!stock) { status = 503; snprintf(msg, sizeof(msg), "Could not verify the console's default fan target"); }
  else if(enabled && (target < BFPILOT_FAN_MIN_C || target > stock)) {
    status = 400;
    snprintf(msg, sizeof(msg), "Choose %d to %d C (never above this console's stock value)", BFPILOT_FAN_MIN_C, stock);
  }
  if(status != 200) { pthread_mutex_unlock(&fan_lock); return ex_send_error(req, status, msg); }
  fan_config_t c = {enabled, enabled ? (int)target : 0, at_start};
  if(!enabled) {
    fan_config_t old;
    if(!config_load(&old)) c.target = old.target;
  }
  if(!enabled) {
    int saved = config_save(&c);
    guard_stop_locked();
    if(saved) {
      pthread_mutex_unlock(&fan_lock);
      return ex_send_error(req, 500, "Fan control is off now, but this could not be saved; it may return when BFpilot starts");
    }
    pthread_mutex_unlock(&fan_lock);
    return ex_send_ok(req, "Fan control is off; the console keeps its current target until it resets it");
  }
  int readback = 0;
  int rc = fan_apply((int)target, &readback, 0);
  bfpilot_log("fan: set %lld C rc=%d readback=%d", target, rc, readback);
  if(rc) {
    guard_stop_locked();
    guard_state("failed", "The fan target did not stick");
    pthread_mutex_unlock(&fan_lock);
    return ex_send_error(req, 502, rc == -EIO ? "The console did not keep the new target" : "The fan device refused the change");
  }
  if(guard_start((int)target)) {
    pthread_mutex_unlock(&fan_lock);
    return ex_send_error(req, 500, "Fan target set, but monitoring could not start. Settings were not saved.");
  }
  int saved = config_save(&c); /* only a target the console accepted */
  pthread_mutex_unlock(&fan_lock);
  if(saved) return ex_send_error(req, 500, "The fan target is set now, but could not be saved for the next start");
  snprintf(msg, sizeof(msg), "Fan target set to %lld C", target);
  return ex_send_ok(req, msg);
}

static int restore_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
  pthread_mutex_lock(&fan_lock);
  guard_stop_locked();
  int stock = stock_known();
  fan_config_t c;
  if(config_load(&c)) memset(&c, 0, sizeof(c));
  c.enabled = 0;
  int saved = config_save(&c);
  int rc = stock ? fan_apply(stock, NULL, 0) : -ENODEV;
  pthread_mutex_unlock(&fan_lock);
  bfpilot_log("fan: restore stock %d rc=%d", stock, rc);
  if(rc) return ex_send_error(req, 502, "Could not restore the stock target");
  if(saved) return ex_send_error(req, 500, "The default target is back, but this could not be saved; the old target may return when BFpilot starts");
  char msg[96];
  snprintf(msg, sizeof(msg), "Restored the stock target (%d C)", stock);
  return ex_send_ok(req, msg);
}

#ifdef BFPILOT_ENABLE_HTTPS
static int github_dns_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
  int on = ex_arg_int(req, "enabled", 0) != 0;
  if(bfpilot_github_dns_set(on)) return ex_send_error(req, 500, "Could not save the setting");
  bfpilot_log("settings: GitHub-only DNS %s", on ? "on" : "off");
  return ex_send_ok(req, on ? "GitHub-only DNS is on" : "GitHub-only DNS is off");
}
#endif

/* Page-side facts for hardware checks (controller key codes, viewport):
 * one short, printable line in the log, at most 200 per BFpilot run. */
static int ui_event_request(const http_request_t *req) {
  static unsigned logged;
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
  char text[96] = "";
  ex_arg(req, "text", text, sizeof(text));
  for(char *c = text; *c; c++)
    if((unsigned char)*c < 0x20 || (unsigned char)*c > 0x7e) *c = '?';
  if(text[0] && __atomic_fetch_add(&logged, 1, __ATOMIC_RELAXED) < 200) bfpilot_log("ui: %s", text);
  return ex_send_ok(req, "");
}

int bfpilot_settings_route(const http_request_t *req, int *handled) {
  *handled = 1;
  const char *p = req->path;
  if(!strcmp(p, "/api/settings/system")) return system_request(req);
  if(ex_is_post(req) && !strcmp(p, "/api/settings/fan")) return fan_request(req);
  if(ex_is_post(req) && !strcmp(p, "/api/settings/fan/restore")) return restore_request(req);
#ifdef BFPILOT_ENABLE_HTTPS
  if(ex_is_post(req) && !strcmp(p, "/api/settings/github-dns")) return github_dns_request(req);
#endif
  if(ex_is_post(req) && !strcmp(p, "/api/settings/ui-event")) return ui_event_request(req);
  *handled = 0;
  return 0;
}
