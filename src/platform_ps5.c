/*
 * BFpilot - console implementation of platform.h.
 *
 * Fan facts (device, ioctl numbers, 28-byte object, byte 5 target) follow
 * drakmor's public PS5 fan-control technical reference; written for BFpilot.
 */
#include "platform.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>

#include "pkg_worker_client.h"

#define ICC_FAN_DEVICE "/dev/icc_fan"
#define ICC_FAN_OPEN_FLAGS 0x10002 /* as used by fan_target and nexHEN */
#define ICC_FAN_GET_CURRENT_DUTY 0xC0148F02UL
#define ICC_FAN_SET_AUTOSERVO 0xC01C8F07UL
#define ICC_FAN_GET_AUTOSERVO 0xC01C8F08UL

int sceKernelGetCpuTemperature(int *celsius);
int sceKernelGetSocSensorTemperature(int sensor, int *celsius);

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
  int rc = sceKernelGetCpuTemperature(&value);
  if(rc) return -EIO;
  *celsius = value;
  return 0;
}

int bfpilot_platform_soc_temp(int sensor, int *celsius) {
  if(sensor < 0 || sensor > 15) return -ENOENT;
  int value = 0;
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
