/*
 * Fake PS5 platform for the host (Linux) build of BFpilot. Tests only.
 *
 * State lives in $BFPILOT_FAKE_DIR (default /tmp/bfhost-fake):
 *   fan.bin        28-byte autoservo object (created with target 91)
 *   fan_fail       if present, fan ioctls fail with EIO
 *   fan_other      if present, its number overrides byte 5 on every GET
 *                  (another tool fighting over the target)
 *   duty, cpu      numbers (defaults 300 and 55)
 *   soc            number of SoC sensors (default 8)
 *   notify_ms      shortest job that sends a finish notice (default 15000)
 *   notify.log     every PS5 notification, one per line
 *   procs.txt      "pid ppid uid rss_kb name behavior" lines; behavior is
 *                  term (exits on SIGTERM), kill (only SIGKILL) or stuck
 *   signals.log    every signal BFpilot sends: "pid sig"
 *   boottime       "sec usec" (default 1797000000 0)
 *   uninstall      "ok" (default: folder disappears after ~1 s) or a hex
 *                  code the console "refuses" with
 *   uninstall.log  every uninstall request
 * No real process is ever signalled and no real title is touched.
 */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "appinst_direct.h"
#include "platform.h"

static pthread_mutex_t fake_lock = PTHREAD_MUTEX_INITIALIZER;

static const char *fake_dir(void) {
  const char *d = getenv("BFPILOT_FAKE_DIR");
  return d && *d ? d : "/tmp/bfhost-fake";
}

static void fake_path(char *out, size_t size, const char *name) {
  snprintf(out, size, "%s/%s", fake_dir(), name);
}

static int fake_exists(const char *name) {
  char p[512];
  fake_path(p, sizeof(p), name);
  return access(p, F_OK) == 0;
}

static long fake_number(const char *name, long fallback) {
  char p[512];
  fake_path(p, sizeof(p), name);
  FILE *f = fopen(p, "r");
  if(!f) return fallback;
  long v = fallback;
  if(fscanf(f, "%li", &v) != 1) v = fallback;
  fclose(f);
  return v;
}

static void fake_log(const char *name, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#include <stdarg.h>
static void fake_log(const char *name, const char *fmt, ...) {
  char p[512];
  fake_path(p, sizeof(p), name);
  mkdir(fake_dir(), 0755);
  FILE *f = fopen(p, "a");
  if(!f) return;
  va_list ap;
  va_start(ap, fmt);
  vfprintf(f, fmt, ap);
  va_end(ap);
  fputc('\n', f);
  fclose(f);
}

uint32_t kernel_get_fw_version(void) { return 0x11600000u; }

int sysctl(const int *name, unsigned int namelen, void *oldp, size_t *oldlenp,
           const void *newp, size_t newlen) {
  (void)name; (void)namelen; (void)oldp; (void)oldlenp; (void)newp; (void)newlen;
  errno = ENOENT;
  return -1;
}

int sysctlbyname(const char *name, void *oldp, size_t *oldlenp,
                 const void *newp, size_t newlen) {
  (void)newp; (void)newlen;
  if(name && !strcmp(name, "kern.version") && oldp && oldlenp) {
    const char *v = "FreeBSD 11.0 host-fake 11.60";
    size_t n = strlen(v) + 1;
    if(*oldlenp < n) { errno = ENOMEM; return -1; }
    memcpy(oldp, v, n);
    *oldlenp = n;
    return 0;
  }
  errno = ENOENT;
  return -1;
}

int bfpilot_appinst_install_tile(unsigned short port, bfpilot_appinst_result_t *result) {
  (void)port;
  if(result) memset(result, 0, sizeof(*result));
  return 0;
}
int bfpilot_appinst_busy(void) { return 0; }
int bfpilot_appinst_firmware_major(void) { return 11; }

/* ---- fan ---- */

static int fan_load(uint8_t obj[BFPILOT_FAN_OBJECT_SIZE]) {
  char p[512];
  fake_path(p, sizeof(p), "fan.bin");
  FILE *f = fopen(p, "rb");
  if(f) {
    size_t n = fread(obj, 1, BFPILOT_FAN_OBJECT_SIZE, f);
    fclose(f);
    if(n == BFPILOT_FAN_OBJECT_SIZE) return 0;
  }
  /* A plausible stock object: ICC result 0, selector 0, target 91, opaque rest. */
  for(int i = 0; i < BFPILOT_FAN_OBJECT_SIZE; i++) obj[i] = (uint8_t)(0x10 + i);
  obj[0] = obj[1] = obj[2] = 0;
  obj[BFPILOT_FAN_TARGET_BYTE] = (uint8_t)fake_number("fan_stock", 91);
  return 0;
}

static int fan_store(const uint8_t obj[BFPILOT_FAN_OBJECT_SIZE]) {
  char p[512];
  mkdir(fake_dir(), 0755);
  fake_path(p, sizeof(p), "fan.bin");
  FILE *f = fopen(p, "wb");
  if(!f) return -errno;
  size_t n = fwrite(obj, 1, BFPILOT_FAN_OBJECT_SIZE, f);
  fclose(f);
  return n == BFPILOT_FAN_OBJECT_SIZE ? 0 : -EIO;
}

int bfpilot_platform_fan_get(uint8_t object[BFPILOT_FAN_OBJECT_SIZE]) {
  pthread_mutex_lock(&fake_lock);
  fake_log("sensor_reads.log", "fan");
  int rc = fake_exists("fan_fail") ? -EIO : fan_load(object);
  if(!rc && fake_exists("fan_other")) object[BFPILOT_FAN_TARGET_BYTE] = (uint8_t)fake_number("fan_other", 80);
  pthread_mutex_unlock(&fake_lock);
  return rc;
}

int bfpilot_platform_fan_set(const uint8_t object[BFPILOT_FAN_OBJECT_SIZE]) {
  pthread_mutex_lock(&fake_lock);
  int rc = fake_exists("fan_fail") ? -EIO : 0;
  if(!rc) {
    /* Record every write: tests check that only byte 5 ever changes. */
    char hex[BFPILOT_FAN_OBJECT_SIZE * 2 + 1];
    for(int i = 0; i < BFPILOT_FAN_OBJECT_SIZE; i++) snprintf(hex + i * 2, 3, "%02x", object[i]);
    fake_log("fan_writes.log", "%s", hex);
    rc = fan_store(object);
  }
  pthread_mutex_unlock(&fake_lock);
  return rc;
}

int bfpilot_platform_fan_duty(unsigned *duty_q10) {
  if(fake_exists("fan_fail")) return -EIO;
  *duty_q10 = (unsigned)fake_number("duty", 300);
  return 0;
}

int bfpilot_platform_cpu_temp(int *celsius) {
  fake_log("sensor_reads.log", "cpu");
  *celsius = (int)fake_number("cpu", 55);
  return 0;
}

int bfpilot_platform_soc_temp(int sensor, int *celsius) {
  if(sensor < 0 || sensor >= fake_number("soc", 8)) return -ENOENT;
  *celsius = 50 + sensor;
  return 0;
}

int bfpilot_platform_firmware(char *out, size_t size) {
  snprintf(out, size, "11.60");
  return 0;
}

int bfpilot_platform_model(char *out, size_t size) {
  snprintf(out, size, "CFI-HOST");
  return 0;
}

long bfpilot_fake_notify_ms(void) { return fake_number("notify_ms", 15000); }

/* The request is 45 bytes of header, then the text (see notify.c). */
int sceKernelSendNotificationRequest(int device, void *request, size_t size, int flags) {
  (void)device; (void)size; (void)flags;
  char p[512];
  fake_path(p, sizeof(p), "notify.log");
  FILE *f = fopen(p, "a");
  if(!f) return -1;
  for(const char *c = (const char *)request + 45; *c; c++) fputc(*c == '\n' ? '|' : *c, f);
  fputc('\n', f);
  fclose(f);
  return 0;
}

/* ---- system menu ----
 * menu.bin is its memory, from MENU_BASE on; uri.log every opened link, and
 * menu-at-open.bin the memory as it was then. */

#define MENU_BASE 0x200e00000ull

static int menu_io(uint64_t address, void *out, const void *in, size_t size) {
  char p[512];
  fake_path(p, sizeof(p), "menu.bin");
  FILE *f = fopen(p, in ? "r+b" : "rb");
  if(!f || address < MENU_BASE || fseek(f, (long)(address - MENU_BASE), SEEK_SET)) { if(f) fclose(f); return -EFAULT; }
  size_t done = in ? fwrite(in, 1, size, f) : fread(out, 1, size, f);
  fclose(f);
  return done == size ? 0 : -EFAULT;
}

int bfpilot_platform_menu_parts(int pid, bfpilot_menu_part_t *parts) {
  char p[512];
  struct stat st;
  (void)pid;
  fake_path(p, sizeof(p), "menu.bin");
  if(stat(p, &st)) return -ENOENT;
  uint64_t end = MENU_BASE + (uint64_t)st.st_size;
  uint64_t split = MENU_BASE + (16u << 20);
  if(fake_exists("menu_split") && end > split) {
    parts[0] = (bfpilot_menu_part_t){split, end, 0};
    parts[1] = (bfpilot_menu_part_t){MENU_BASE, split, 0};
    return 2;
  }
  parts[0] = (bfpilot_menu_part_t){MENU_BASE, end, 0};
  return 1;
}

int bfpilot_platform_menu_read(int pid, uint64_t address, void *out, size_t size) {
  (void)pid;
  return menu_io(address, out, NULL, size);
}

int bfpilot_platform_menu_change(int pid, const bfpilot_menu_change_t *list, int count) {
  uint8_t now[2];
  (void)pid;
  fake_log("menu_pauses.log", "%d", count);
  if(fake_exists("menu_readonly")) return -EPERM;
  for(int i = 0; i < count; i++)
    if(menu_io(list[i].address, now, NULL, list[i].size) || memcmp(now, list[i].from, list[i].size)) return -ESTALE;
  for(int i = 0; i < count; i++) if(menu_io(list[i].address, NULL, list[i].to, list[i].size)) return -EFAULT;
  return 0;
}

int bfpilot_platform_open_uri(const char *uri) {
  char from[512], to[512], command[1100];
  fake_log("uri.log", "%s", uri);
  if(fake_exists("uri_fail")) return -EREMOTEIO;
  fake_path(from, sizeof(from), "menu.bin");
  fake_path(to, sizeof(to), "menu-at-open.bin");
  snprintf(command, sizeof(command), "cp --sparse=always '%s' '%s' 2>/dev/null", from, to);
  if(system(command)) return 0;
  return 0;
}

void bfpilot_platform_go_home(void) {
  fake_log("home.log", "%s", "home");
}

/* ---- processes ---- */

typedef struct {
  int pid, ppid;
  unsigned uid;
  long rss_kb;
  char name[24], behavior[12];
  unsigned long long started_us;
} fake_proc;

static int procs_load(fake_proc *out, int max) {
  char p[512];
  fake_path(p, sizeof(p), "procs.txt");
  FILE *f = fopen(p, "r");
  int n = 0;
  if(!f) return 0;
  char line[256];
  while(n < max && fgets(line, sizeof(line), f)) {
    fake_proc *x = &out[n];
    memset(x, 0, sizeof(*x));
    if(sscanf(line, "%d %d %u %ld %23s %11s %llu", &x->pid, &x->ppid, &x->uid, &x->rss_kb, x->name,
              x->behavior, &x->started_us) >= 5) {
      if(!x->started_us) x->started_us = (unsigned)x->pid;
      n++;
    }
  }
  fclose(f);
  return n;
}

static void procs_store(const fake_proc *in, int n) {
  char p[512], tmp[520];
  fake_path(p, sizeof(p), "procs.txt");
  snprintf(tmp, sizeof(tmp), "%s.tmp", p);
  FILE *f = fopen(tmp, "w");
  if(!f) return;
  for(int i = 0; i < n; i++)
    fprintf(f, "%d %d %u %ld %s %s %llu\n", in[i].pid, in[i].ppid, in[i].uid, in[i].rss_kb, in[i].name,
            in[i].behavior[0] ? in[i].behavior : "term", in[i].started_us);
  fclose(f);
  rename(tmp, p);
}

int bfpilot_platform_processes(bfpilot_proc_t *out, int max) {
  pthread_mutex_lock(&fake_lock);
  static fake_proc list[512];
  int n = procs_load(list, 512);
  int count = 0;
  if(count < max) {
    /* BFpilot itself, named like every elfldr payload. */
    memset(&out[count], 0, sizeof(out[count]));
    out[count].pid = getpid();
    out[count].ppid = 1;
    out[count].rss_bytes = 40ull << 20;
    snprintf(out[count].name, sizeof(out[count].name), "payload.elf");
    count++;
  }
  for(int i = 0; i < n && count < max; i++) {
    bfpilot_proc_t *p = &out[count++];
    memset(p, 0, sizeof(*p));
    p->pid = list[i].pid;
    p->ppid = list[i].ppid;
    p->uid = list[i].uid;
    p->started_us = list[i].started_us;
    p->rss_bytes = (uint64_t)list[i].rss_kb << 10;
    snprintf(p->name, sizeof(p->name), "%s", list[i].name);
  }
  pthread_mutex_unlock(&fake_lock);
  return count;
}

int bfpilot_platform_signal(int pid, int sig) {
  if(pid == getpid()) return -EPERM; /* never signal the real test server */
  pthread_mutex_lock(&fake_lock);
  fake_log("signals.log", "%d %d", pid, sig);
  static fake_proc list[512];
  int n = procs_load(list, 512), found = -1;
  for(int i = 0; i < n; i++) if(list[i].pid == pid) found = i;
  int rc = found < 0 ? -ESRCH : 0;
  if(found >= 0 && sig != 0) {
    const char *b = list[found].behavior;
    int dies = (sig == SIGKILL && strcmp(b, "stuck")) || (sig == SIGTERM && (!b[0] || !strcmp(b, "term")));
    if(dies) {
      memmove(&list[found], &list[found + 1], sizeof(list[0]) * (size_t)(n - found - 1));
      procs_store(list, n - 1);
    } else if(sig == SIGTERM && !strcmp(b, "reuse")) {
      list[found].started_us++;
      procs_store(list, n);
    }
  }
  pthread_mutex_unlock(&fake_lock);
  return rc;
}

int bfpilot_platform_alive(int pid) {
  if(pid == getpid()) return 1;
  pthread_mutex_lock(&fake_lock);
  static fake_proc list[512];
  int n = procs_load(list, 512), alive = 0;
  for(int i = 0; i < n; i++) if(list[i].pid == pid) alive = 1;
  pthread_mutex_unlock(&fake_lock);
  return alive;
}

int bfpilot_platform_boot_time(int64_t *sec, int64_t *usec) {
  char p[512];
  fake_path(p, sizeof(p), "boottime");
  long long s = 1797000000, u = 0;
  FILE *f = fopen(p, "r");
  if(f) {
    if(fscanf(f, "%lld %lld", &s, &u) < 1) s = 1797000000;
    fclose(f);
  }
  *sec = s;
  *usec = u;
  return 0;
}

/* ---- uninstall ---- */

struct removal { char path[256]; };

static void remove_tree(const char *path) {
  char cmd[600];
  /* Fixture paths only: the server runs in a mount namespace over test trees. */
  snprintf(cmd, sizeof(cmd), "rm -rf -- '%s'", path);
  if(system(cmd) != 0) fake_log("uninstall.log", "remove failed %s", path);
}

static void *removal_thread(void *arg) {
  struct removal *r = arg;
  usleep(1000 * 1000);
  remove_tree(r->path);
  free(r);
  return NULL;
}

int bfpilot_platform_uninstall(int kind, const char *title_id, const char *label,
                               int *sony_rc, char *message, size_t message_size) {
  if(sony_rc) *sony_rc = 0;
  fake_log("uninstall.log", "%d %s %s", kind, title_id, label ? label : "-");
  char mode[32] = "ok";
  char p[512];
  fake_path(p, sizeof(p), "uninstall");
  FILE *f = fopen(p, "r");
  if(f) { if(fscanf(f, "%31s", mode) != 1) snprintf(mode, sizeof(mode), "ok"); fclose(f); }
  if(strcmp(mode, "ok")) {
    unsigned code = (unsigned)strtoul(mode, NULL, 16);
    if(sony_rc) *sony_rc = (int)code;
    snprintf(message, message_size, "The console refused to uninstall %s (0x%08X). Nothing was deleted.",
             title_id, code);
    return -EREMOTEIO;
  }
  static const char *const bases[] = {"/user", "/mnt/ext0/user", "/mnt/ext1/user"};
  for(size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); i++) {
    char path[256];
    if(kind == BFPILOT_UNINSTALL_APP) snprintf(path, sizeof(path), "%s/app/%s", bases[i], title_id);
    else if(kind == BFPILOT_UNINSTALL_PATCH) snprintf(path, sizeof(path), "%s/patch/%s", bases[i], title_id);
    else snprintf(path, sizeof(path), "%s/addcont/%s/%s", bases[i], title_id, label);
    struct stat st;
    if(stat(path, &st)) continue;
    struct removal *r = calloc(1, sizeof(*r));
    if(!r) return -ENOMEM;
    snprintf(r->path, sizeof(r->path), "%s", path);
    pthread_t t;
    if(pthread_create(&t, NULL, removal_thread, r)) { free(r); return -EAGAIN; }
    pthread_detach(t);
  }
  snprintf(message, message_size, "The console is removing %s", title_id);
  return 0;
}

