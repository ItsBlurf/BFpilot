/*
 * BFpilot - console implementation of platform.h.
 *
 * Fan facts (device, ioctl numbers, 28-byte object, byte 5 target) follow
 * drakmor's public PS5 fan-control technical reference; written for BFpilot.
 */
#include "platform.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/param.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

#include "diag.h"
#include "fs_at.h"
#include "kernel_guard.h"
#include "pkg_worker_client.h"

#define ICC_FAN_DEVICE "/dev/icc_fan"
#define ICC_FAN_OPEN_FLAGS 0x10002 /* as used by fan_target and nexHEN */
#define ICC_FAN_GET_CURRENT_DUTY 0xC0148F02UL
#define ICC_FAN_SET_AUTOSERVO 0xC01C8F07UL
#define ICC_FAN_GET_AUTOSERVO 0xC01C8F08UL

/* A payload does not start when a normal import is missing from the console's
 * firmware. Anything BFpilot can work without is weak, or loaded on first use. */
int sceKernelGetCpuTemperature(int *celsius) __attribute__((weak));
int sceKernelGetSocSensorTemperature(int sensor, int *celsius) __attribute__((weak));

typedef struct { uint64_t size; char text[28]; uint32_t version; } sw_version_t;
int sceKernelGetProsperoSystemSwVersion(sw_version_t *version) __attribute__((weak));
int sceKernelGetHwModelName(char *name) __attribute__((weak));

static int fan_open(void) {
  int fd = open(ICC_FAN_DEVICE, ICC_FAN_OPEN_FLAGS);
  if(fd < 0) fd = open(ICC_FAN_DEVICE, O_RDWR);
  return fd < 0 ? -errno : fd;
}

int bfpilot_platform_fan_get(uint8_t object[BFPILOT_FAN_OBJECT_SIZE]) {
  int fd = fan_open();
  if(fd < 0) return fd;
  uint8_t buffer[BFPILOT_FAN_OBJECT_SIZE] = {0};
  buffer[2] = 0; /* selector 0: the default profile */
  int rc = ioctl(fd, ICC_FAN_GET_AUTOSERVO, buffer) < 0 ? -errno : 0;
  close(fd);
  if(!rc) memcpy(object, buffer, sizeof(buffer));
  return rc;
}

int bfpilot_platform_fan_set(const uint8_t object[BFPILOT_FAN_OBJECT_SIZE]) {
  int fd = fan_open();
  if(fd < 0) return fd;
  uint8_t buffer[BFPILOT_FAN_OBJECT_SIZE];
  memcpy(buffer, object, sizeof(buffer));
  int rc = ioctl(fd, ICC_FAN_SET_AUTOSERVO, buffer) < 0 ? -errno : 0;
  close(fd);
  return rc;
}

int bfpilot_platform_fan_duty(unsigned *duty_q10) {
  int fd = fan_open();
  if(fd < 0) return fd;
  uint8_t data[20] = {0};
  int rc = ioctl(fd, ICC_FAN_GET_CURRENT_DUTY, data) < 0 ? -errno : 0;
  close(fd);
  if(!rc) {
    uint16_t v;
    memcpy(&v, data + 2, sizeof(v));
    *duty_q10 = v;
  }
  return rc;
}

int bfpilot_platform_cpu_temp(int *celsius) {
  int value = 0;
  if(!sceKernelGetCpuTemperature) return -ENOTSUP;
  int rc = sceKernelGetCpuTemperature(&value);
  if(rc) return -EIO;
  *celsius = value;
  return 0;
}

int bfpilot_platform_soc_temp(int sensor, int *celsius) {
  if(sensor < 0 || sensor > 15) return -ENOENT;
  int value = 0;
  if(!sceKernelGetSocSensorTemperature) return -ENOTSUP;
  int rc = sceKernelGetSocSensorTemperature(sensor, &value);
  if(rc) return -ENOENT;
  *celsius = value;
  return 0;
}

int bfpilot_platform_firmware(char *out, size_t size) {
  sw_version_t v = {.size = sizeof(v)};
  if(!sceKernelGetProsperoSystemSwVersion) return -ENOSYS;
  if(sceKernelGetProsperoSystemSwVersion(&v) || !v.version) return -EIO;
  /* 0x11600001 is 11.60 */
  snprintf(out, size, "%x.%02x", v.version >> 24, (v.version >> 16) & 0xff);
  return 0;
}

int bfpilot_platform_model(char *out, size_t size) {
  char name[1024] = ""; /* the call takes no size */
  if(!sceKernelGetHwModelName) return -ENOSYS;
  if(sceKernelGetHwModelName(name)) return -EIO;
  name[sizeof(name) - 1] = 0;
  snprintf(out, size, "%.60s", name);
  return 0;
}

int bfpilot_platform_menu_parts(int pid, bfpilot_menu_part_t *parts) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid};
  size_t size = 0;
  if(sysctl(mib, 4, NULL, &size, NULL, 0) < 0) return -errno;
  size += size / 4 + 4096; /* the menu keeps mapping while we ask */
  char *map = malloc(size);
  if(!map) return -ENOMEM;
  if(sysctl(mib, 4, map, &size, NULL, 0) < 0) { int e = errno; free(map); return -e; }
  int count = 0;
  const size_t needed = offsetof(struct kinfo_vmentry, kve_protection) + sizeof(int);
  for(size_t off = 0; off < size;) {
    const struct kinfo_vmentry *e = (const struct kinfo_vmentry *)(map + off);
    if(size - off < needed || e->kve_structsize < (int)needed || (size_t)e->kve_structsize > size - off) {
      count = -EIO;
      break;
    }
    off += (size_t)e->kve_structsize;
    if((e->kve_type != KVME_TYPE_DEFAULT && e->kve_type != KVME_TYPE_SWAP) ||
       e->kve_protection != (KVME_PROT_READ | KVME_PROT_WRITE) ||
       e->kve_end <= e->kve_start || e->kve_end - e->kve_start < (8u << 20)) continue;
    unsigned used = e->kve_resident > 0 ? (unsigned)e->kve_resident : 0;
    int i = count;
    while(i && (parts[i-1].resident < used ||
          (parts[i-1].resident == used && parts[i-1].end - parts[i-1].start < e->kve_end - e->kve_start))) {
      if(i < BFPILOT_MENU_PARTS) parts[i] = parts[i-1];
      i--;
    }
    if(i < BFPILOT_MENU_PARTS) {
      parts[i] = (bfpilot_menu_part_t){e->kve_start, e->kve_end, used};
      if(count < BFPILOT_MENU_PARTS) count++;
    }
  }
  free(map);
  return count ? count : -ENOENT;
}

int bfpilot_platform_menu_read(int pid, uint64_t address, void *out, size_t size) {
  bfpilot_kernel_begin();
  errno = 0;
  int rc = mdbg_copyout(pid, (intptr_t)address, out, size) ? -(errno ? errno : EIO) : 0;
  bfpilot_kernel_end();
  return rc;
}

/* The system lets nobody write another program's memory directly (the SDK's
 * mdbg_copyin gets "not permitted" on 11.60), except its debugger. */
#define DEBUGGER_AUTHID 0x4800000000010003ull
#define STOP_WAIT_MS 2000

static int debugger(int request, int pid, void *address, int data) {
  return bfpilot_syscall(SYS_ptrace, request, pid, (long)(uintptr_t)address, data, 0) ? -errno : 0;
}

static int debugger_copy(int op, int pid, uint64_t address, void *data, size_t size) {
  struct ptrace_io_desc io = {.piod_op = op, .piod_offs = (void *)(uintptr_t)address, .piod_addr = data, .piod_len = size};
  int rc = debugger(PT_IO, pid, &io, 0);
  return rc ? rc : io.piod_len == size ? 0 : -EIO;
}

/* Waits for the stop that attaching asked for. Other signals can come first;
 * the program gets them, or the last one through *signal when time is up. */
static int wait_for_stop(int pid, int *signal) {
  for(int waited = 0; waited < STOP_WAIT_MS * 1000; waited += 500) {
    int status = 0, rc = waitpid(pid, &status, WNOHANG);
    if(rc < 0) return -errno;
    if(!rc) { usleep(500); continue; }
    if(!WIFSTOPPED(status)) return -ESRCH;
    if(WSTOPSIG(status) == SIGSTOP) return 0;
    *signal = WSTOPSIG(status);
    if(!debugger(PT_CONTINUE, pid, (void *)1, *signal)) *signal = 0;
  }
  return -ETIMEDOUT;
}

static int change_stopped(int pid, const bfpilot_menu_change_t *list, int count) {
  for(int i = 0; i < count; i++) {
    uint8_t now[2] = {0};
    int rc = debugger_copy(PIOD_READ_D, pid, list[i].address, now, list[i].size);
    if(rc) return rc;
    if(memcmp(now, list[i].from, list[i].size)) return -ESTALE;
  }
  for(int i = 0; i < count; i++) {
    uint8_t to[2] = {list[i].to[0], list[i].to[1]};
    int rc = debugger_copy(PIOD_WRITE_D, pid, list[i].address, to, list[i].size);
    if(rc) return rc;
  }
  return 0;
}

int bfpilot_platform_menu_change(int pid, const bfpilot_menu_change_t *list, int count) {
  uint8_t all[16], caps[16];
  const int self = getpid();
  memset(all, 0xff, sizeof(all));
  /* Held until the menu runs again: BFpilot's own exit waits for this lock,
   * and a program whose debugger exits is ended with it. */
  bfpilot_kernel_begin();
  uint64_t authid = kernel_get_ucred_authid(self);
  int rc = !authid || kernel_get_ucred_caps(self, caps) ? -EPERM : 0;
  if(!rc) {
    if(kernel_set_ucred_authid(self, DEBUGGER_AUTHID) || kernel_set_ucred_caps(self, all)) rc = -EPERM;
    if(!rc && !(rc = debugger(PT_ATTACH, pid, NULL, 0))) {
      int signal = 0, released = -1;
      rc = wait_for_stop(pid, &signal);
      if(!rc) rc = change_stopped(pid, list, count);
      for(int i = 0; i < 100 && (released = debugger(PT_DETACH, pid, (void *)1, signal)) && released != -ESRCH; i++) usleep(20 * 1000);
      if(released && !rc) rc = released;
    }
    (void)kernel_set_ucred_authid(self, authid);
    (void)kernel_set_ucred_caps(self, caps);
  }
  bfpilot_kernel_end();
  return rc;
}

int sceKernelLoadStartModule(const char *path, size_t args, const void *argp, uint32_t flags, void *option, int *result);
static int system_functions(const char *library, int count, const char *const *names, intptr_t *found) {
  int module = sceKernelLoadStartModule(library, 0, NULL, 0, NULL, NULL);
  if(module <= 0) return -ENOENT;
  bfpilot_kernel_begin();
  int missing = 0;
  for(int i = 0; i < count; i++) missing += !(found[i] = kernel_dynlib_dlsym(-1, (uint32_t)module, names[i]));
  bfpilot_kernel_end();
  return missing ? -ENOENT : 0;
}

static intptr_t grow_file;
static void find_grow_file(void) {
  static const char *const name = "sceFsBfsExtendFile";
  if(system_functions("/system/priv/lib/libSceFsInternalForVsh.sprx", 1, &name, &grow_file)) grow_file = 0;
}

int bfpilot_platform_grow_file(int fd, int64_t length) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, find_grow_file);
  return grow_file ? ((int (*)(int, off_t))grow_file)(fd, (off_t)length) : -ENOENT;
}

int bfpilot_platform_open_uri(const char *uri) {
  static const char *const user_names[2] = {"sceUserServiceInitialize", "sceUserServiceGetForegroundUser"};
  static const char *const link_names[2] = {"sceShellUIUtilInitialize", "sceShellUIUtilLaunchByUri"};
  static intptr_t user[2], link[2]; /* fullscreen.c lets one caller in at a time */
  struct { uint32_t size; int32_t user; } param = {sizeof(param), -1};
  if(!link[1]) {
    intptr_t f[2];
    int rc = system_functions("/system/common/lib/libSceUserService.sprx", 2, user_names, user);
    if(!rc) rc = system_functions("/system_ex/common_ex/lib/libSceShellUIUtil.sprx", 2, link_names, f);
    if(rc) return rc;
    (void)((int (*)(const void *))user[0])(NULL); /* refuses harmlessly when already started */
    if(((int (*)(void))f[0])() < 0) return -EREMOTEIO;
    link[0] = f[0];
    link[1] = f[1];
  }
  if(((int (*)(int32_t *))user[1])(&param.user) < 0) return -ESRCH;
  return ((int (*)(const char *, const void *))link[1])(uri, &param) < 0 ? -EREMOTEIO : 0;
}

static atomic_int g_home_done;

static void *go_home_thread(void *unused) {
  static const char *const name = "sceSystemServiceNavigateToGoHome";
  intptr_t home;
  (void)unused;
  int rc = system_functions("/system/common/lib/libSceSystemService.sprx", 1, &name, &home);
  if(!rc) rc = ((int (*)(void))home)();
  bfpilot_log("go home rc=0x%08x", (unsigned)rc);
  atomic_store(&g_home_done, 1);
  return NULL;
}

void bfpilot_platform_go_home(void) {
  pthread_t thread;
  if(pthread_create(&thread, NULL, go_home_thread, NULL)) return;
  (void)pthread_detach(thread);
  for(int i = 0; i < 20 && !atomic_load(&g_home_done); i++) usleep(50 * 1000);
}

/* The console's kinfo_proc matches the SDK layout for these fields; check the
 * offsets the reference implementations rely on. */
_Static_assert(offsetof(struct kinfo_proc, ki_structsize) == 0, "kinfo_proc ABI");
_Static_assert(offsetof(struct kinfo_proc, ki_pid) == 72, "kinfo_proc ABI");
_Static_assert(offsetof(struct kinfo_proc, ki_rssize) == 264, "kinfo_proc ABI");
_Static_assert(offsetof(struct kinfo_proc, ki_comm) == 447, "kinfo_proc ABI");

int bfpilot_platform_processes(bfpilot_proc_t *out, int max) {
  int mib[3] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC};
  size_t size = 0;
  if(sysctl(mib, 3, NULL, &size, NULL, 0) < 0) return -errno;
  char *buffer = NULL;
  for(int attempt = 0; attempt < 4; attempt++) {
    size += size / 4 + 4096;
    free(buffer);
    buffer = malloc(size);
    if(!buffer) return -ENOMEM;
    if(sysctl(mib, 3, buffer, &size, NULL, 0) == 0) break;
    if(errno != ENOMEM) { int e = errno; free(buffer); return -e; }
    if(attempt == 3) { free(buffer); return -ENOMEM; }
  }
  long page = sysconf(_SC_PAGESIZE);
  if(page <= 0) page = 16384;
  int count = 0;
  size_t off = 0;
  while(off + sizeof(int) <= size && count < max) {
    const struct kinfo_proc *k = (const struct kinfo_proc *)(buffer + off);
    int stride = k->ki_structsize;
    if(stride < (int)offsetof(struct kinfo_proc, ki_comm) + 20 || off + (size_t)stride > size) break;
    bfpilot_proc_t *p = &out[count++];
    memset(p, 0, sizeof(*p));
    p->pid = k->ki_pid;
    p->ppid = k->ki_ppid;
    p->uid = (unsigned)k->ki_uid;
    if(k->ki_start.tv_sec > 0 && k->ki_start.tv_usec >= 0 && k->ki_start.tv_usec < 1000000)
      p->started_us = (uint64_t)k->ki_start.tv_sec * 1000000 + (uint64_t)k->ki_start.tv_usec;
    p->rss_bytes = k->ki_rssize > 0 ? (uint64_t)k->ki_rssize * (uint64_t)page : 0;
    memcpy(p->name, k->ki_comm, 19);
    p->name[19] = 0;
    off += (size_t)stride;
  }
  free(buffer);
  return count;
}

int bfpilot_platform_signal(int pid, int sig) {
  return kill(pid, sig) < 0 ? -errno : 0;
}

int bfpilot_platform_alive(int pid) {
  if(kill(pid, 0) == 0) return 1;
  if(errno == ESRCH) return 0;
  return errno == EPERM ? 1 : -errno;
}

int bfpilot_platform_boot_time(int64_t *sec, int64_t *usec) {
  int mib[2] = {CTL_KERN, KERN_BOOTTIME};
  struct timeval tv;
  size_t size = sizeof(tv);
  if(sysctl(mib, 2, &tv, &size, NULL, 0) < 0) return -errno;
  *sec = tv.tv_sec;
  *usec = tv.tv_usec;
  return 0;
}

int bfpilot_platform_uninstall(int kind, const char *title_id, const char *label,
                               int *sony_rc, char *message, size_t message_size) {
  return bfpilot_pkg_worker_uninstall(kind, title_id, label, sony_rc, message, message_size);
}
