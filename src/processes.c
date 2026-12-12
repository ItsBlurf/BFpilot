/*
 * BFpilot - running payloads. See processes.h.
 */
#include "processes.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "diag.h"
#include "extras_util.h"
#include "platform.h"

#define PROC_MAX 1024
#define ATTR_MAX 64
#define ATTR_WINDOW_MS 3000
#define ATTR_SETTLE_MS 500

typedef struct {
  bfpilot_proc_t process;
  int helper;
  char label[96];
} attribution_t;

static pthread_mutex_t attr_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t launch_lock = PTHREAD_MUTEX_INITIALIZER;
static attribution_t attrs[ATTR_MAX];
static int attr_next;

static int name_is_payload(const char *name) {
  size_t n = strlen(name);
  return n >= 4 && !strcmp(name + n - 4, ".elf");
}

/* Helpers of BFpilot that name themselves when they start (the archive and
 * package source services). The package worker keeps the loader's name. */
static int name_is_own_helper(const char *name) {
  return !strcmp(name, "bfpilot-7zip") || !strcmp(name, "bf-pkg-source.elf");
}

/* The loader and the usual loader-hosted services keep the console usable. */
static int name_is_loader(const char *name) {
  static const char *const prefixes[] = {"elfldr", "websrv", "shsrv", "ftpsrv", "klogsrv",
                                         "gdbsrv", "kstuff", "etaHEN", NULL};
  for(int i = 0; prefixes[i]; i++)
    if(!strncasecmp(name, prefixes[i], strlen(prefixes[i]))) return 1;
  return 0;
}

/* Sony's own processes. Several system services are .elf files too
 * (mini-syscore.elf, SceSysCore.elf, AgcCompositor.elf, orbis_audiod.elf,
 * fs_cleaner.elf), so the name suffix alone never makes a payload. */
static int name_is_sony(const char *name) {
  return !strncmp(name, "Sce", 3) || !strncmp(name, "mini-syscore", 12);
}

static const bfpilot_proc_t *find_pid(const bfpilot_proc_t *list, int n, int pid) {
  for(int i = 0; i < n; i++) if(list[i].pid == pid) return &list[i];
  return NULL;
}

/* A payload is a .elf process that the loader (or another payload) started,
 * or one that runs directly under the console's first process, as loader-
 * started daemons do (seen on 11.60: pldmgr.elf, kstuff.elf under pid 1).
 * Children of SceSysCore and everything else stay system processes. */
static int is_payload(const bfpilot_proc_t *list, int n, const bfpilot_proc_t *p, int depth) {
  if(p->pid <= 1 || p->ppid <= 0 || name_is_sony(p->name) || !name_is_payload(p->name)) return 0;
  if(p->ppid == 1) return 1;
  const bfpilot_proc_t *parent = find_pid(list, n, p->ppid);
  if(!parent) return 0;
  if(name_is_loader(parent->name)) return 1;
  return depth < 4 && is_payload(list, n, parent, depth + 1);
}

static int snapshot_pids(int **out) {
  bfpilot_proc_t *list = calloc(PROC_MAX, sizeof(*list));
  if(!list) return -ENOMEM;
  int n = bfpilot_platform_processes(list, PROC_MAX);
  if(n < 0) { free(list); return n; }
  int *pids = calloc((size_t)n + 1, sizeof(int));
  if(!pids) { free(list); return -ENOMEM; }
  for(int i = 0; i < n; i++) pids[i] = list[i].pid;
  free(list);
  *out = pids;
  return n;
}

void bfpilot_proc_launch_begin(bfpilot_launch_mark_t *mark) {
  memset(mark, 0, sizeof(*mark));
  /* One launch at a time so before/after windows never overlap. */
  pthread_mutex_lock(&launch_lock);
  int n = snapshot_pids(&mark->pids);
  if(n >= 0) { mark->count = n; mark->valid = 1; }
}

/* A payload may rename itself after it starts; pid and start time stay. */
static int same_start(const bfpilot_proc_t *a, const bfpilot_proc_t *b) {
  return a->pid == b->pid && a->started_us && a->started_us == b->started_us;
}

static int same_process(const bfpilot_proc_t *a, const bfpilot_proc_t *b) {
  return same_start(a, b) && a->uid == b->uid && !strcmp(a->name, b->name);
}

static void remember(const bfpilot_proc_t *p, const char *label, int helper) {
  pthread_mutex_lock(&attr_lock);
  for(int i = 0; i < ATTR_MAX; i++)
    if(attrs[i].process.pid == p->pid) attrs[i].process.pid = 0;
  attribution_t *a = &attrs[attr_next];
  attr_next = (attr_next + 1) % ATTR_MAX;
  a->process = *p;
  a->helper = helper;
  snprintf(a->label, sizeof(a->label), "%s", label ? label : "payload");
  pthread_mutex_unlock(&attr_lock);
  bfpilot_log("processes: pid %d attributed to BFpilot launch (%s%s)", p->pid, label ? label : "payload",
              helper ? ", helper" : "");
}

void bfpilot_proc_launch_end(bfpilot_launch_mark_t *mark, const char *label, int helper, int sent) {
  if(mark->valid && sent) {
    bfpilot_proc_t *list = calloc(PROC_MAX, sizeof(*list));
    int found = 0;
    /* The loader reports no pid, so ours is the only new payload. It has to
     * stay the only one, and the same one, for a moment: if another tool starts
     * a payload too, neither gets the label and Stop asks twice. */
    bfpilot_proc_t ours = {0};
    int settled = 0;
    for(int waited = 0; list && waited <= ATTR_WINDOW_MS + ATTR_SETTLE_MS; waited += 250) {
      if(waited) usleep(250 * 1000);
      int n = bfpilot_platform_processes(list, PROC_MAX);
      const bfpilot_proc_t *candidate = NULL;
      int own_helper = 0;
      found = 0;
      for(int i = 0; i < n; i++) {
        int known = 0;
        for(int j = 0; j < mark->count && !known; j++) known = mark->pids[j] == list[i].pid;
        if(known || !list[i].started_us) continue;
        if(name_is_own_helper(list[i].name)) { own_helper = 1; continue; }
        if(!is_payload(list, n, &list[i], 0)) continue;
        candidate = &list[i];
        found++;
      }
      if(helper && own_helper) break; /* recognised by its name from now on */
      if(found > 1) { bfpilot_log("processes: ambiguous launch, %d new payload processes", found); break; }
      if(!ours.pid) {
        if(found) ours = *candidate;
        else if(waited >= ATTR_WINDOW_MS) break;
        continue;
      }
      if(!found || !same_start(&ours, candidate)) break; /* ended or replaced */
      settled += 250;
      if(settled >= ATTR_SETTLE_MS) { remember(&ours, label, helper); break; }
    }
    free(list);
  }
  free(mark->pids);
  mark->pids = NULL;
  pthread_mutex_unlock(&launch_lock);
}

static int attribution(const bfpilot_proc_t *p, char *label, size_t label_size, int *helper) {
  int found = 0;
  pthread_mutex_lock(&attr_lock);
  for(int i = 0; i < ATTR_MAX; i++) {
    if(!same_start(&attrs[i].process, p)) continue;
    snprintf(label, label_size, "%s", attrs[i].label);
    if(helper) *helper = attrs[i].helper;
    found = 1;
  }
  pthread_mutex_unlock(&attr_lock);
  return found;
}

enum { KIND_SELF, KIND_HELPER, KIND_LOADER, KIND_OURS, KIND_PAYLOAD, KIND_SYSTEM };
static const char *const kind_names[] = {"bfpilot", "helper", "loader", "started", "payload", "system"};

static int classify(const bfpilot_proc_t *list, int n, const bfpilot_proc_t *p, char *label, size_t label_size) {
  int helper = 0;
  label[0] = 0;
  if(p->pid == getpid()) return KIND_SELF;
  if(p->pid <= 1 || p->ppid <= 0 || name_is_sony(p->name)) return KIND_SYSTEM;
  if(name_is_loader(p->name)) return KIND_LOADER;
  if(name_is_own_helper(p->name)) return KIND_HELPER;
  if(!is_payload(list, n, p, 0)) return KIND_SYSTEM;
  if(attribution(p, label, label_size, &helper)) return helper ? KIND_HELPER : KIND_OURS;
  return KIND_PAYLOAD;
}

static void process_identity(const bfpilot_proc_t *p, char *out, size_t size) {
  snprintf(out, size, "%llu:%u:%s", (unsigned long long)p->started_us, p->uid, p->name);
}

static int list_request(const http_request_t *req) {
  bfpilot_proc_t *list = calloc(PROC_MAX, sizeof(*list));
  if(!list) return ex_send_error(req, 500, "Out of memory");
  int n = bfpilot_platform_processes(list, PROC_MAX);
  if(n < 0) { free(list); return ex_send_error(req, 500, "Could not read the process list"); }
  int show_system = ex_arg_int(req, "system", 0) != 0;
  jw_buf b = {0};
  jw_fmt(&b, "{\"ok\":true,\"self\":%d,\"processes\":[", (int)getpid());
  int first = 1;
  for(int i = 0; i < n; i++) {
    char label[96];
    int kind = classify(list, n, &list[i], label, sizeof(label));
    if(kind == KIND_SYSTEM && !show_system) continue;
    jw_raw(&b, first ? "{" : ",{");
    first = 0;
    jw_fmt(&b, "\"pid\":%d,\"ppid\":%d,\"rss\":%llu,\"name\":", list[i].pid, list[i].ppid,
           (unsigned long long)list[i].rss_bytes);
    jw_str(&b, list[i].name);
    jw_raw(&b, ",\"kind\":");
    jw_str(&b, kind_names[kind]);
    jw_raw(&b, ",\"label\":");
    jw_str(&b, label);
    char identity[80];
    process_identity(&list[i], identity, sizeof(identity));
    jw_raw(&b, ",\"identity\":");
    jw_str(&b, identity);
    jw_fmt(&b, ",\"stoppable\":%s}", list[i].started_us && (kind == KIND_OURS || kind == KIND_PAYLOAD) ? "true" : "false");
  }
  jw_raw(&b, "]}");
  free(list);
  return ex_send_json(req, 200, &b);
}

static int wait_gone(int pid, int ms) {
  for(int waited = 0; waited <= ms; waited += 50) {
    int alive = bfpilot_platform_alive(pid);
    if(alive == 0) return 1;
    usleep(50 * 1000);
  }
  return 0;
}

static int stop_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Stop needs a confirmed request");
  long long pid = ex_arg_int(req, "pid", 0);
  if(pid <= 1 || pid > 0x7fffffff) return ex_send_error(req, 400, "Invalid process");
  /* Classify from a fresh list: never trust a pid the page remembered. */
  bfpilot_proc_t *list = calloc(PROC_MAX, sizeof(*list));
  if(!list) return ex_send_error(req, 500, "Out of memory");
  int n = bfpilot_platform_processes(list, PROC_MAX), index = -1;
  if(n < 0) { free(list); return ex_send_error(req, 503, "Could not verify the process list"); }
  for(int i = 0; i < n; i++) if(list[i].pid == pid) index = i;
  if(index < 0) { free(list); return ex_send_error(req, 404, "That process is no longer running"); }
  char label[96];
  int kind = classify(list, n, &list[index], label, sizeof(label));
  bfpilot_proc_t target = list[index];
  free(list);
  if(kind == KIND_SELF) return ex_send_error(req, 403, "Use Exit to stop BFpilot");
  if(kind == KIND_HELPER) return ex_send_error(req, 403, "BFpilot needs this helper; it stops with BFpilot");
  if(kind == KIND_LOADER) return ex_send_error(req, 403, "The payload loader and its services are protected");
  if(kind == KIND_SYSTEM) return ex_send_error(req, 403, "System processes are protected");
  char expected[80], requested[80];
  process_identity(&target, expected, sizeof(expected));
  if(!target.started_us || !ex_arg(req, "identity", requested, sizeof(requested)) || strcmp(expected, requested))
    return ex_send_error(req, 412, "The process changed or could not be verified. Refresh Running.");
  if(kind == KIND_PAYLOAD && ex_arg_int(req, "foreign", 0) != 1)
    return ex_send_error(req, 409, "This payload was not started by BFpilot; confirm again to stop it");
  bfpilot_log("processes: stop pid %lld (%s, %s)", pid, target.name, kind_names[kind]);
  int rc = bfpilot_platform_signal((int)pid, SIGTERM);
  if(rc == -ESRCH) return ex_send_ok(req, "It had already stopped");
  if(rc) return ex_send_error(req, 500, "Could not signal the process");
  if(wait_gone((int)pid, 1500)) return ex_send_ok(req, "Stopped");
  list = calloc(PROC_MAX, sizeof(*list));
  if(!list) return ex_send_error(req, 503, "Could not verify the process before forcing stop");
  n = bfpilot_platform_processes(list, PROC_MAX);
  const bfpilot_proc_t *current = find_pid(list, n, (int)pid);
  int present = current != NULL;
  int verified = current && same_process(&target, current) &&
                 classify(list, n, current, label, sizeof(label)) == kind;
  free(list);
  if(n < 0) return ex_send_error(req, 503, "Could not verify the process before forcing stop");
  if(!present) return ex_send_ok(req, "Stopped");
  if(!verified) return ex_send_error(req, 412, "The process changed. No forced stop was sent.");
  rc = bfpilot_platform_signal((int)pid, SIGKILL);
  if(rc && rc != -ESRCH) return ex_send_error(req, 500, "Could not force the process to stop");
  if(wait_gone((int)pid, 2000)) return ex_send_ok(req, "Stopped (forced)");
  return ex_send_error(req, 504, "It is still running");
}

int bfpilot_processes_route(const http_request_t *req, int *handled) {
  *handled = 1;
  if(!strcmp(req->path, "/api/system/processes")) return list_request(req);
  if(!strcmp(req->path, "/api/system/processes/stop")) return stop_request(req);
  *handled = 0;
  return 0;
}
