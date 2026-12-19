/*
 * BFpilot - BFpilot over the whole TV. See fullscreen.h.
 * Written for BFpilot (MIT) from the console's own menu script; the idea of a
 * fullscreen browser on the PS5 comes from owendswang (see NOTICE.md).
 */
#include "fullscreen.h"

#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "diag.h"
#include "extras_util.h"
#include "paths.h"
#include "platform.h"

/* The menu loads each script bundle 16 KB into a 1 MB step of its heap. */
#define BUNDLE_STEP 0x100000u
#define BUNDLE_OFFSET 0x4000u
/* A cold boot can leave long gaps before and between the menu scripts.
 * Bound the work by the mapped range and a fixed budget, never by blanks. */
#define HEADER_LIMIT 4096u
#define BUNDLES_MAX 64
#define TOTAL_MAX_BYTES (128u << 20)
#define BUNDLE_MAX_BYTES (32u << 20)
#define READ_BYTES (256u * 1024u)
#define OPEN_WAIT_MS 8000
#define ANY (-1)

/* Hermes bytecode version 89. The changed number is ANY in the pattern and
 * must hold either its old or its new value. */
typedef struct {
  const char *name;
  unsigned char home;      /* the bundle it must be in, see below */
  unsigned char temporary; /* put back after the page opened */
  unsigned char at, width; /* the number inside the pattern */
  uint16_t from, to;
  unsigned char size;
  int16_t code[28];
} spot_t;

enum { HOME_LINK, HOME_BROWSER, HOMES };
enum { SPOT_WIDTH, SPOT_HEIGHT, SPOT_MAX_WIDTH, SPOT_MAX_HEIGHT, SPOT_SQUARE, SPOTS };

static const spot_t spots[SPOTS] = {
  /* width = size === "s" ? 464 : 1540 */
  {"width", HOME_LINK, 1, 12, 2, 1540, 1920, 17,
   {0x84, 0x6a, ANY, 1, 0x6d, ANY, 0xd0, 1, 0, 0, 0x6d, ANY, ANY, ANY, 0, 0, 0x85}},
  /* {width: w, height: 810} put into {selected: ...} */
  {"height", HOME_LINK, 1, 6, 2, 810, 1080, 24,
   {0x3d, ANY, ANY, ANY, 0x6d, ANY, ANY, ANY, 0, 0, 0x3d, ANY, ANY, ANY, 3, ANY, 0x3e, ANY, ANY, ANY, ANY, 3, ANY, 0x3d}},
  /* if(width > 1752) width = 1752 */
  {"max width", HOME_LINK, 0, 8, 2, 1752, 1920, 24,
   {0x6a, ANY, 1, 0x6a, ANY, 3, 0x6d, ANY, ANY, ANY, 0, 0, 0xa6, 0x43, ANY, ANY, 8, 0, ANY, 0x98, 0x3a, 0, ANY, 0x30}},
  /* if(height > max) height = max; with the height itself as max: never */
  {"max height", HOME_LINK, 0, 5, 1, 2, 1, 24,
   {0x6a, ANY, 1, 0x6a, ANY, ANY, 0x6d, ANY, 0x72, 1, 0, 0, 0xa6, 0x43, ANY, ANY, 8, 0, ANY, 0x98, 0x3a, 0, ANY, 0x30}},
  /* square: if(!openedAtNormalSize) toggle; the jump now leads to the return */
  {"square", HOME_BROWSER, 0, 4, 1, 7, 3, 28,
   {0x8e, 0x0a, ANY, 0x90, ANY, 1, 0x74, 1, 0x5a, 1, 0x2e, 1, 0, 0, 0x35, 0, 1, 6, ANY, ANY, 0x4f, 0, 0, 1, 0x74, 0, 0x5a, 0}},
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER; /* one opening at a time */
static struct { int pid; uint64_t at[SPOTS]; } g_found;    /* guarded by g_lock */
static atomic_int g_page_ready;

static uint16_t number(const unsigned char *p, int width) {
  return (uint16_t)(width == 1 ? p[0] : p[0] | p[1] << 8);
}

static int matches(const spot_t *s, const unsigned char *p) {
  for(int i = 0; i < s->size; i++) if(s->code[i] != ANY && s->code[i] != p[i]) return 0;
  uint16_t value = number(p + s->at, s->width);
  return value == s->from || value == s->to;
}

static int menu_pid(void) {
  enum { MAX = 1024 };
  bfpilot_proc_t *list = malloc(MAX * sizeof(*list));
  int n = list ? bfpilot_platform_processes(list, MAX) : -ENOMEM, pid = 0;
  for(int i = 0; i < n; i++) if(!strcmp(list[i].name, "SceShellUI")) pid = list[i].pid;
  free(list);
  return pid ? pid : n < 0 ? n : -ESRCH;
}

typedef struct { uint64_t at[SPOTS]; int count[SPOTS]; } hits_t;

/* Looks for every spot in one loaded bundle. */
static int search_bundle(int pid, uint64_t start, uint32_t size, unsigned char *buffer, hits_t *hits) {
  enum { OVERLAP = 32 };
  memset(hits, 0, sizeof(*hits));
  unsigned char first[256] = {0}; /* most bytes cannot begin any pattern */
  for(int s = 0; s < SPOTS; s++) first[spots[s].code[0]] = 1;
  for(uint32_t done = 0; done < size;) {
    uint32_t want = size - done < READ_BYTES ? size - done : READ_BYTES;
    int rc = bfpilot_platform_menu_read(pid, start + done, buffer, want);
    if(rc) return rc;
    uint32_t last = done + want == size;
    for(uint32_t i = 0; i + OVERLAP <= want || (last && i < want); i++) {
      if(!first[buffer[i]]) continue;
      for(int s = 0; s < SPOTS; s++) {
        if(buffer[i] != spots[s].code[0] || i + spots[s].size > want || !matches(&spots[s], buffer + i)) continue;
        hits->at[s] = start + done + i + spots[s].at;
        hits->count[s]++;
      }
    }
    if(last) break;
    done += want - OVERLAP + 1;
  }
  return 0;
}

/* Fills g_found, or leaves it empty and returns -ENOTSUP when any spot is
 * missing or not the only one of its kind. */
static int find_spots(int pid) {
  bfpilot_menu_part_t parts[BFPILOT_MENU_PARTS];
  int count = bfpilot_platform_menu_parts(pid, parts), rc = 0;
  if(count < 0) return count;
  unsigned char *buffer = malloc(READ_BYTES);
  if(!buffer) return -ENOMEM;
  struct timespec t0, t1;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  uint64_t at[SPOTS] = {0};
  int homes[HOMES] = {0}, bundles = 0;
  unsigned headers = 0;
  uint64_t bytes = 0;
  int used = 0;
  /* Never infer uniqueness from a prefix. Check the budget for every
   * selected region before reading any of them, including the last slot. */
  unsigned planned = 0;
  for(int i = 0; i < count; i++) {
    uint64_t start = parts[i].start, end = parts[i].end;
    uint64_t skip = (BUNDLE_STEP - start % BUNDLE_STEP) % BUNDLE_STEP;
    if(start >= end || skip >= end - start) { rc = -ENOTSUP; break; }
    parts[i].start += skip;
    uint64_t span = end - parts[i].start;
    uint64_t slots = span / BUNDLE_STEP + (span % BUNDLE_STEP >= BUNDLE_OFFSET + 64);
    if(slots > HEADER_LIMIT - planned) { rc = -ENOTSUP; break; }
    planned += (unsigned)slots;
  }
  for(int i = 0; i < count && !rc; i++) {
    uint64_t end = parts[i].end;
    used++;
    for(uint64_t step = parts[i].start; end - step >= BUNDLE_OFFSET + 64;) {
      uint32_t head[16];
      headers++;
      uint64_t header = step + BUNDLE_OFFSET;
      step += end - step < BUNDLE_STEP ? end - step : BUNDLE_STEP;
      if((rc = bfpilot_platform_menu_read(pid, header, head, sizeof(head)))) break;
      /* "RNPSHEDR", then at word 7 the offset and at word 9 the size of the script. */
      if(memcmp(head, "RNPSHEDR", 8) || head[7] < 64 || head[7] > 0x10000 || !head[9] || head[9] > BUNDLE_MAX_BYTES) continue;
      if((uint64_t)head[7] + head[9] > end - header ||
         bundles >= BUNDLES_MAX || bytes + head[9] > TOTAL_MAX_BYTES) {
        rc = -ENOTSUP;
        break;
      }
      bundles++;
      bytes += head[9];
      hits_t hits;
      if((rc = search_bundle(pid, header + head[7], head[9], buffer, &hits))) break;
      const int mark[HOMES] = {SPOT_WIDTH, SPOT_SQUARE}; /* the spot only its home has */
      for(int home = 0; home < HOMES; home++) {
        if(!hits.count[mark[home]]) continue;
        homes[home]++;
        for(int s = 0; s < SPOTS; s++)
          if(spots[s].home == home) at[s] = hits.count[s] == 1 ? hits.at[s] : 0;
      }
    }
  }
  free(buffer);
  if(!rc && headers != planned) rc = -ENOTSUP;
  for(int s = 0; !rc && s < SPOTS; s++) if(!at[s] || homes[spots[s].home] != 1) rc = -ENOTSUP;
  clock_gettime(CLOCK_MONOTONIC, &t1);
  bfpilot_log("fullscreen: searched %d bundles, %llu KB, %lld ms, parts=%d/%d headers=%u link=%d browser=%d rc=%d", bundles,
              (unsigned long long)(bytes >> 10),
              (long long)((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000),
              used, count, headers, homes[HOME_LINK], homes[HOME_BROWSER], rc);
  if(rc) return rc;
  g_found.pid = pid;
  memcpy(g_found.at, at, sizeof(at));
  return 0;
}

/* Reads the whole pattern again, so a reused address is never written. */
static int check_spot(int s, uint16_t *value) {
  unsigned char now[sizeof(spots[0].code) / sizeof(spots[0].code[0])];
  int rc = bfpilot_platform_menu_read(g_found.pid, g_found.at[s] - spots[s].at, now, spots[s].size);
  if(rc) return rc;
  if(!matches(&spots[s], now)) return -ESTALE;
  *value = number(now + spots[s].at, spots[s].width);
  return 0;
}

/* All of them in one pause of the menu. Without all, only the temporary ones. */
static int set_spots(int on, int all) {
  bfpilot_menu_change_t list[SPOTS];
  uint16_t value;
  int count = 0, rc;
  for(int s = 0; s < SPOTS; s++) {
    uint16_t want = on ? spots[s].to : spots[s].from;
    if(!all && !spots[s].temporary) continue;
    if((rc = check_spot(s, &value))) return rc;
    if(value == want) continue;
    list[count++] = (bfpilot_menu_change_t){g_found.at[s], spots[s].width, {(uint8_t)value, (uint8_t)(value >> 8)},
                                           {(uint8_t)want, (uint8_t)(want >> 8)}};
  }
  if(count && (rc = bfpilot_platform_menu_change(g_found.pid, list, count))) return rc;
  for(int s = 0; s < SPOTS; s++) {
    if(!all && !spots[s].temporary) continue;
    if((rc = check_spot(s, &value))) return rc;
    if(value != (on ? spots[s].to : spots[s].from)) return -EIO;
  }
  return 0;
}

static int put_back(int all) {
  int rc = set_spots(0, all);
  return rc ? set_spots(0, all) : 0;
}

static int prepare(int *restore_error) {
  int pid = menu_pid(), rc = 0;
  if(pid < 0) return pid;
  uint16_t value;
  if(g_found.pid == pid) for(int s = 0; s < SPOTS && !rc; s++) rc = check_spot(s, &value);
  if(g_found.pid != pid || rc) {
    g_found.pid = 0;
    if((rc = find_spots(pid))) return rc;
  }
  rc = set_spots(1, 1);
  if(rc) *restore_error = put_back(1);
  return rc;
}

static void percent(jw_buf *b, const char *text) {
  for(const unsigned char *p = (const unsigned char *)text; *p; p++) {
    if((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("-_.~", *p))
      jw_rawn(b, (const char *)p, 1);
    else jw_fmt(b, "%%%02X", *p);
  }
}

static int open_link(int full, unsigned short port, const char *view, const char *path) {
  jw_buf url = {0}, param = {0}, link = {0};
  jw_fmt(&url, "http://127.0.0.1:%u/?fullscreen=%d", (unsigned)port, full);
  if(*view) { jw_raw(&url, "&view="); percent(&url, view); }
  if(*path) { jw_raw(&url, "#"); percent(&url, path); }
  jw_raw(&param, "{\"url\":");
  jw_str(&param, url.data ? url.data : "");
  /* No split screen: the menu would take the square button for "Resize Card",
   * and in Files that button selects. The home screen icon opens it like this. */
  jw_raw(&param, ",\"size\":\"m\",\"enableSplitScreen\":false");
  jw_raw(&param, full ? ",\"hideHeader\":true}" : "}");
  jw_raw(&link, "pscontrolcenter:main?target=action-card&type=ActionCardWebBrowser&mode=selected&anchor=");
  percent(&link, "{\"vertical\":\"center\",\"horizontal\":\"center\"}");
  jw_raw(&link, "&param=");
  percent(&link, param.data ? param.data : "");
  int rc = url.failed || param.failed || link.failed || !link.data ? -ENOMEM : bfpilot_platform_open_uri(link.data);
  jw_free(&url); jw_free(&param); jw_free(&link);
  return rc;
}

int bfpilot_fullscreen_open(int full, unsigned short port, const char *view, const char *path) {
  if(pthread_mutex_trylock(&g_lock)) return -EBUSY;
  atomic_store(&g_page_ready, 0);
  int waited = 0, back = 0, ready = 0, rc = full ? prepare(&back) : 0;
  if(rc) bfpilot_log("fullscreen: the menu could not be changed rc=%d", rc);
  else {
    rc = open_link(full, port, view, path);
    /* The new page asks for "ready" once it runs: by then the menu has read
     * the numbers. */
    while(!rc && !(ready = atomic_load(&g_page_ready)) && waited < OPEN_WAIT_MS) { usleep(50 * 1000); waited += 50; }
    if(full) back = put_back(0);
    bfpilot_log("fullscreen: %s link rc=%d page=%d after %d ms, sizes put back rc=%d", full ? "on" : "off", rc, ready, waited, back);
    if(!rc && !ready) rc = -ETIMEDOUT;
  }
  if(back) {
    bfpilot_log("fullscreen: could not restore the menu rc=%d", back);
    rc = -EINPROGRESS; /* the menu may still be in its temporary state */
  }
  pthread_mutex_unlock(&g_lock);
  return rc;
}

/* The port this request came in on. */
static unsigned short own_port(int fd) {
  struct sockaddr_in a = {0};
  socklen_t size = sizeof(a);
  if(getsockname(fd, (struct sockaddr *)&a, &size) || !a.sin_port) return BFPILOT_DEFAULT_WEB_PORT;
  return ntohs(a.sin_port);
}

static int open_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
  long long on = ex_arg_int(req, "on", -1);
  if(on != 0 && on != 1) return ex_send_error(req, 400, "Choose on or off");
  /* Where to continue. The page ignores a section or folder it does not know. */
  char view[16] = "", path[1024] = "";
  if(!ex_arg(req, "view", view, sizeof(view))) view[0] = 0;
  if(!ex_arg(req, "path", path, sizeof(path))) path[0] = 0;
  int rc = bfpilot_fullscreen_open((int)on, own_port(req->fd), view, path);
  if(!rc) return ex_send_ok(req, on ? "Fullscreen is on" : "Fullscreen is off");
  return ex_send_error(req, rc == -EBUSY ? 409 : rc == -ENOTSUP ? 501 : 500,
                       rc == -EINPROGRESS ? "Could not restore the PS5 menu. Close the browser and check the menu." :
                            rc == -EBUSY ? "Fullscreen is already opening" :
                       rc == -ENOTSUP ? "Fullscreen unavailable. Keep using this window or try again later." :
                       rc == -ETIMEDOUT ? "The PS5 did not open the page" : "Could not open fullscreen");
}

int bfpilot_fullscreen_route(const http_request_t *req, int *handled) {
  *handled = 1;
  if(ex_is_post(req) && !strcmp(req->path, "/api/settings/fullscreen")) return open_request(req);
  if(ex_is_post(req) && !strcmp(req->path, "/api/settings/fullscreen/ready")) {
    if(!ex_action_ok(req)) return ex_send_error(req, 403, "Needs a confirmed request");
    atomic_store(&g_page_ready, 1);
    return ex_send_ok(req, "Ready");
  }
  *handled = 0;
  return 0;
}
