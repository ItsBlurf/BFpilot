/*
 * BFpilot - Autoload. See autoload.h. Written for BFpilot (MIT).
 */
#include "autoload.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "app_settings.h"
#include "diag.h"
#include "extras_util.h"
#include "paths.h"
#include "payloads.h"
#include "platform.h"

#define CONFIG_PATH BFPILOT_DATA_DIR "/autoload.json"
#define STATE_PATH BFPILOT_DATA_DIR "/autoload-state.json"

typedef struct {
  char name[EX_NAME_CAP];
  int delay_ms;
  int enabled;
} entry_t;

typedef struct {
  int enabled;
  int wait_ms;
  entry_t entries[BFPILOT_AUTOLOAD_MAX];
  int count;
} config_t;

/* Run status, shown in the page. */
static struct {
  pthread_mutex_t lock;
  char state[16]; /* idle countdown running done cancelled skipped failed */
  char message[160];
  int manual;
  int64_t started_at, countdown_until_ms;
  int count;
  struct { char name[EX_NAME_CAP]; char status[12]; char message[96]; } items[BFPILOT_AUTOLOAD_MAX];
  atomic_int cancel;
  int busy;
} run = {.lock = PTHREAD_MUTEX_INITIALIZER, .state = "idle"};

static pthread_mutex_t config_lock = PTHREAD_MUTEX_INITIALIZER;

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int entry_name_ok(const char *name) {
  return ex_payload_name(name) && strncasecmp(name, "bfpilot", 7) != 0;
}

/* Parse a config document; unknown or invalid entries are rejected as a whole
 * so a saved list is always exactly what the page showed. */
static int config_parse(const char *text, size_t size, config_t *c, char *error, size_t error_size) {
  memset(c, 0, sizeof(*c));
  jl_doc d;
  if(jl_parse(&d, text, size, 512)) {
    snprintf(error, error_size, "The autoload list is not valid JSON");
    jl_free(&d);
    return -EINVAL;
  }
  const jl_node *root = jl_root(&d);
  int rc = 0;
  c->enabled = jl_get_bool(&d, root, "enabled", 0);
  long long wait = jl_get_int64(&d, root, "wait_ms", BFPILOT_AUTOLOAD_WAIT_MS);
  if(wait < BFPILOT_AUTOLOAD_WAIT_MIN_MS || wait > BFPILOT_AUTOLOAD_WAIT_MAX_MS) {
    snprintf(error, error_size, "The wait before autoload must be %d to %d seconds",
             BFPILOT_AUTOLOAD_WAIT_MIN_MS / 1000, BFPILOT_AUTOLOAD_WAIT_MAX_MS / 1000);
    rc = -ERANGE;
  }
  c->wait_ms = (int)wait;
  const jl_node *list = jl_get(&d, root, "entries");
  if(!rc && list && list->type != JL_ARRAY) rc = -EINVAL;
  if(!rc && list && list->count > BFPILOT_AUTOLOAD_MAX) {
    snprintf(error, error_size, "At most %d payloads can be autoloaded", BFPILOT_AUTOLOAD_MAX);
    rc = -E2BIG;
  }
  for(const jl_node *n = jl_first(&d, list); !rc && n; n = jl_next(&d, n)) {
    entry_t *e = &c->entries[c->count];
    if(n->type != JL_OBJECT || jl_get_string(&d, n, "name", e->name, sizeof(e->name)) || !entry_name_ok(e->name)) {
      snprintf(error, error_size, "Only .elf, .bin or .js files from Payloads can be autoloaded");
      rc = -EINVAL;
      break;
    }
    long long delay = jl_get_int64(&d, n, "delay_ms", 0);
    if(delay < 0 || delay > BFPILOT_AUTOLOAD_DELAY_MAX_MS) {
      snprintf(error, error_size, "Delays must be 0 to %d seconds", BFPILOT_AUTOLOAD_DELAY_MAX_MS / 1000);
      rc = -ERANGE;
      break;
    }
    e->delay_ms = (int)delay;
    e->enabled = jl_get_bool(&d, n, "enabled", 1);
    c->count++;
  }
  /* Keep the full list visible so an old duplicate can be removed in the UI. */
  for(int i = 0; !rc && i < c->count; i++) {
    for(int j = 0; j < i; j++) {
      if(strcmp(c->entries[i].name, c->entries[j].name)) continue;
      snprintf(error, error_size, "Each payload can appear only once in the autoload list");
      rc = -EINVAL;
      break;
    }
  }
  if(rc == -EINVAL && !error[0]) snprintf(error, error_size, "The autoload list is malformed");
  jl_free(&d);
  return rc;
}

static int config_load(config_t *c, char *error, size_t error_size) {
  char *text = NULL;
  size_t size = 0;
  error[0] = 0;
  int rc = ex_read_file(CONFIG_PATH, 64 * 1024, &text, &size);
  if(rc == -ENOENT) { memset(c, 0, sizeof(*c)); c->wait_ms = BFPILOT_AUTOLOAD_WAIT_MS; return 0; }
  if(rc) { snprintf(error, error_size, "Cannot read the autoload list"); return rc; }
  rc = config_parse(text, size, c, error, error_size);
  free(text);
  return rc;
}

static void config_json(jw_buf *b, const config_t *c, int with_exists) {
  jw_fmt(b, "{\"enabled\":%s,\"wait_ms\":%d,\"entries\":[", c->enabled ? "true" : "false", c->wait_ms);
  for(int i = 0; i < c->count; i++) {
    jw_raw(b, i ? ",{\"name\":" : "{\"name\":");
    jw_str(b, c->entries[i].name);
    jw_fmt(b, ",\"delay_ms\":%d,\"enabled\":%s", c->entries[i].delay_ms, c->entries[i].enabled ? "true" : "false");
    if(with_exists) jw_fmt(b, ",\"exists\":%s", bfpilot_payloads_exists(c->entries[i].name) ? "true" : "false");
    jw_raw(b, "}");
  }
  jw_raw(b, "]}");
}

/* 1: ran this boot, 0: did not, -1: the record cannot be trusted. */
static int boot_marker_matches(int64_t sec) {
  char *text = NULL;
  size_t size = 0;
  int rc = ex_read_file(STATE_PATH, 4096, &text, &size);
  if(rc) return rc == -ENOENT ? 0 : -1;
  jl_doc d;
  int same = -1;
  if(!jl_parse(&d, text, size, 16)) {
    /* The boot time can be adjusted by a clock change by up to a second or two;
     * treat a small difference as the same boot. */
    long long s = jl_get_int64(&d, jl_root(&d), "boot_sec", -1);
    if(s >= 0) same = s - sec <= 2 && sec - s <= 2;
  }
  jl_free(&d);
  free(text);
  return same;
}

static int boot_marker_write(int64_t sec, int64_t usec) {
  jw_buf b = {0};
  jw_fmt(&b, "{\"boot_sec\":%lld,\"boot_usec\":%lld,\"ran_at\":%lld}", (long long)sec, (long long)usec,
         (long long)ex_now());
  int rc = ex_write_json_atomic(STATE_PATH, &b);
  jw_free(&b);
  return rc;
}

static void set_state(const char *state, const char *message) {
  pthread_mutex_lock(&run.lock);
  snprintf(run.state, sizeof(run.state), "%s", state);
  snprintf(run.message, sizeof(run.message), "%s", message ? message : "");
  pthread_mutex_unlock(&run.lock);
}

static void set_item(int i, const char *status, const char *message) {
  pthread_mutex_lock(&run.lock);
  snprintf(run.items[i].status, sizeof(run.items[i].status), "%s", status);
  snprintf(run.items[i].message, sizeof(run.items[i].message), "%s", message ? message : "");
  pthread_mutex_unlock(&run.lock);
}

/* Sleep in small steps so Cancel acts quickly. Returns 1 when cancelled. */
static int wait_ms(int ms) {
  for(int waited = 0; waited < ms; waited += 100) {
    if(run.cancel) return 1;
    usleep(100 * 1000);
  }
  return run.cancel != 0;
}

typedef struct { config_t config; int manual; } run_arg_t;

static void *run_thread(void *arg) {
  run_arg_t *a = arg;
  config_t *c = &a->config;
  if(!a->manual) {
    int64_t sec = 0, usec = 0;
    if(bfpilot_platform_boot_time(&sec, &usec)) {
      set_state("failed", "The console boot time is unavailable; autoload did not run");
      goto out;
    }
    int ran = boot_marker_matches(sec);
    if(ran < 0) {
      /* Running twice can crash the console, so count this boot as done. */
      int rc = boot_marker_write(sec, usec);
      set_state("failed", rc ? "The record of the last run cannot be read or replaced; nothing was launched"
                             : "The record of the last run was damaged; nothing was launched. Autoload works again after the next console start");
      bfpilot_log("autoload: run record unreadable, rewrite rc=%d", rc);
      goto out;
    }
    if(ran) {
      set_state("skipped", "It runs again after the PS5 restarts");
      bfpilot_log("autoload: already ran this boot");
      goto out;
    }
    pthread_mutex_lock(&run.lock);
    snprintf(run.state, sizeof(run.state), "countdown");
    run.message[0] = 0;
    run.countdown_until_ms = now_ms() + c->wait_ms;
    pthread_mutex_unlock(&run.lock);
    if(wait_ms(c->wait_ms)) {
      /* Cancelling counts as this boot's run: it does not come back on reload. */
      set_state("cancelled", boot_marker_write(sec, usec)
                ? "This could not be saved: the countdown returns if BFpilot restarts"
                : "It runs again after the PS5 restarts");
      goto out;
    }
    if(boot_marker_write(sec, usec)) {
      set_state("failed", "Cannot record the autoload run; nothing was launched");
      goto out;
    }
  }
  set_state("running", "");
  bfpilot_log("autoload: %s run of %d entries", a->manual ? "manual" : "boot", c->count);
  int failed = 0;
  for(int i = 0; i < c->count; i++) {
    entry_t *e = &c->entries[i];
    if(!e->enabled) { set_item(i, "off", "Turned off"); continue; }
    if(!bfpilot_payloads_exists(e->name)) { set_item(i, "missing", "Not in Payloads; skipped"); failed++; continue; }
    set_item(i, "waiting", "");
    if(wait_ms(e->delay_ms)) {
      for(int j = i; j < c->count; j++) set_item(j, "cancelled", "");
      set_state("cancelled", "");
      goto out;
    }
    set_item(i, "running", "Sending");
    int rc = bfpilot_payloads_launch(e->name);
    bfpilot_log("autoload: %s rc=%d", e->name, rc);
    if(rc) {
      failed++;
      set_item(i, "failed", rc == -ECONNREFUSED ? "The payload loader did not answer" : "Could not send");
    } else {
      set_item(i, "sent", "");
    }
  }
  set_state("done", failed ? "Some payloads could not be sent" : "");
  /* Nobody has the page open after a console start: always worth a notice. */
  if(!a->manual) bfpilot_notify_job(failed ? "Autoload finished with problems" : "Autoload finished",
                                    failed ? "Open BFpilot to see which payloads could not be sent" : "", LONG_MAX);
out:
  pthread_mutex_lock(&run.lock);
  run.busy = 0;
  pthread_mutex_unlock(&run.lock);
  free(a);
  return NULL;
}

/* Starts a run; returns 0, -EBUSY, -ENOENT (nothing to run) or -errno. */
static int start_run(int manual, char *error, size_t error_size) {
  run_arg_t *a = calloc(1, sizeof(*a));
  if(!a) {
    snprintf(error, error_size, "Out of memory starting autoload");
    return -ENOMEM;
  }
  pthread_mutex_lock(&config_lock);
  int rc = config_load(&a->config, error, error_size);
  pthread_mutex_unlock(&config_lock);
  if(rc) { free(a); return rc; }
  if(!manual && !a->config.enabled) { free(a); return -ENOENT; }
  if(!a->config.count) { free(a); return -ENOENT; }
  pthread_mutex_lock(&run.lock);
  if(run.busy) { pthread_mutex_unlock(&run.lock); free(a); return -EBUSY; }
  run.busy = 1;
  run.cancel = 0;
  run.manual = manual;
  run.started_at = ex_now();
  run.countdown_until_ms = 0;
  run.count = a->config.count;
  for(int i = 0; i < a->config.count; i++) {
    snprintf(run.items[i].name, sizeof(run.items[i].name), "%s", a->config.entries[i].name);
    snprintf(run.items[i].status, sizeof(run.items[i].status), "queued");
    run.items[i].message[0] = 0;
  }
  snprintf(run.state, sizeof(run.state), "running");
  pthread_mutex_unlock(&run.lock);
  a->manual = manual;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&attr, 128 * 1024);
  pthread_t t;
  rc = pthread_create(&t, &attr, run_thread, a);
  pthread_attr_destroy(&attr);
  if(rc) {
    free(a);
    pthread_mutex_lock(&run.lock);
    run.busy = 0;
    snprintf(run.state, sizeof(run.state), "failed");
    pthread_mutex_unlock(&run.lock);
    return -rc;
  }
  return 0;
}

int bfpilot_autoload_busy(void) {
  pthread_mutex_lock(&run.lock);
  int busy = run.busy;
  pthread_mutex_unlock(&run.lock);
  return busy;
}

void bfpilot_autoload_start(void) {
  char error[160] = "";
  int rc = start_run(0, error, sizeof(error));
  if(rc && rc != -ENOENT) bfpilot_log("autoload: not started (%d) %s", rc, error);
}

static int status_request(const http_request_t *req) {
  config_t *c = calloc(1, sizeof(*c));
  if(!c) return ex_send_error(req, 500, "Out of memory");
  char error[160] = "";
  pthread_mutex_lock(&config_lock);
  int rc = config_load(c, error, sizeof(error));
  pthread_mutex_unlock(&config_lock);
  jw_buf b = {0};
  jw_raw(&b, "{\"ok\":true,\"config\":");
  config_json(&b, c, 1);
  jw_raw(&b, ",\"config_error\":");
  jw_str(&b, rc ? error : "");
  pthread_mutex_lock(&run.lock);
  int64_t left = run.countdown_until_ms && !strcmp(run.state, "countdown") ? run.countdown_until_ms - now_ms() : 0;
  jw_raw(&b, ",\"run\":{\"state\":");
  jw_str(&b, run.state);
  jw_raw(&b, ",\"message\":");
  jw_str(&b, run.message);
  jw_fmt(&b, ",\"manual\":%s,\"started_at\":%lld,\"countdown_ms\":%lld,\"items\":[", run.manual ? "true" : "false",
         (long long)run.started_at, (long long)(left > 0 ? left : 0));
  for(int i = 0; i < run.count; i++) {
    jw_raw(&b, i ? ",{\"name\":" : "{\"name\":");
    jw_str(&b, run.items[i].name);
    jw_raw(&b, ",\"status\":");
    jw_str(&b, run.items[i].status);
    jw_raw(&b, ",\"message\":");
    jw_str(&b, run.items[i].message);
    jw_raw(&b, "}");
  }
  jw_fmt(&b, "]},\"limits\":{\"entries\":%d,\"delay_ms\":%d,\"wait_min_ms\":%d,\"wait_max_ms\":%d}}", BFPILOT_AUTOLOAD_MAX,
         BFPILOT_AUTOLOAD_DELAY_MAX_MS, BFPILOT_AUTOLOAD_WAIT_MIN_MS, BFPILOT_AUTOLOAD_WAIT_MAX_MS);
  pthread_mutex_unlock(&run.lock);
  free(c);
  return ex_send_json(req, 200, &b);
}

static int save_request(const http_request_t *req, const char *body, size_t body_size) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
  if(!body || !body_size) return ex_send_error(req, 400, "Send the autoload list");
  config_t *c = calloc(1, sizeof(*c));
  if(!c) return ex_send_error(req, 500, "Out of memory");
  char error[160] = "";
  int rc = config_parse(body, body_size, c, error, sizeof(error));
  if(rc) { free(c); return ex_send_error(req, 400, error); }
  jw_buf b = {0};
  config_json(&b, c, 0);
  pthread_mutex_lock(&config_lock);
  rc = ex_write_json_atomic(CONFIG_PATH, &b);
  pthread_mutex_unlock(&config_lock);
  jw_free(&b);
  free(c);
  if(rc) return ex_send_error(req, 500, "Could not save the autoload list");
  return ex_send_ok(req, "Saved");
}

int bfpilot_autoload_route(const http_request_t *req, const char *body, size_t body_size, int *handled) {
  *handled = 1;
  const char *p = req->path;
  if(!strcmp(p, "/api/payloads/autoload")) return status_request(req);
  if(ex_is_post(req) && !strcmp(p, "/api/payloads/autoload/save")) return save_request(req, body, body_size);
  if(ex_is_post(req) && !strcmp(p, "/api/payloads/autoload/cancel")) {
    if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
    pthread_mutex_lock(&run.lock);
    int busy = run.busy;
    if(busy) run.cancel = 1;
    pthread_mutex_unlock(&run.lock);
    return ex_send_ok(req, busy ? "Cancelling" : "Nothing is running");
  }
  if(ex_is_post(req) && !strcmp(p, "/api/payloads/autoload/run")) {
    if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
    char error[160] = "";
    int rc = start_run(1, error, sizeof(error));
    if(rc == -EBUSY) return ex_send_error(req, 409, "Autoload is already running");
    if(rc == -ENOENT) return ex_send_error(req, 400, "The list is empty");
    if(rc) return ex_send_error(req, rc == -EINVAL ? 400 : 500, error[0] ? error : "Could not start");
    return ex_send_ok(req, "Running the list now");
  }
  *handled = 0;
  return 0;
}
