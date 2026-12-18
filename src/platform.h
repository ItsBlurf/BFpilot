/*
 * BFpilot - console-only operations used by the 0.5.0 extras.
 *
 * platform_ps5.c implements these on the console. The host test build links
 * scripts/host/platform_fake.c instead, which keeps scriptable state in
 * $BFPILOT_FAKE_DIR so every feature can be exercised on a PC first.
 * All functions return 0 or a negative errno value unless noted.
 */
#pragma once

#include <errno.h>
#include <stddef.h>

/* "The console refused" (FreeBSD has no EREMOTEIO; 121 is unused there). */
#ifndef EREMOTEIO
#define EREMOTEIO 121
#endif
#include <stdint.h>

/* ---- fan (/dev/icc_fan) ---- */
#define BFPILOT_FAN_OBJECT_SIZE 28
#define BFPILOT_FAN_TARGET_BYTE 5

/* GET the runtime autoservo object for selector 0 (ioctl 0xC01C8F08). */
int bfpilot_platform_fan_get(uint8_t object[BFPILOT_FAN_OBJECT_SIZE]);
/* SET a complete object (ioctl 0xC01C8F07). Callers only pass an object that
 * was just read, with byte 5 changed. */
int bfpilot_platform_fan_set(const uint8_t object[BFPILOT_FAN_OBJECT_SIZE]);
/* Current fan duty in Q10 (1024 = 100%), ioctl 0xC0148F02. */
int bfpilot_platform_fan_duty(unsigned *duty_q10);

/* ---- temperatures ---- */
int bfpilot_platform_cpu_temp(int *celsius);
/* The system does not name its SoC sensors. Public measurements on a PS5 Pro
 * found this one follows the GPU's power closest (see NOTICE.md). */
#define BFPILOT_SOC_SENSOR_GPU 7
/* Returns -ENOENT for a sensor the console does not have. */
int bfpilot_platform_soc_temp(int sensor, int *celsius);

/* ---- console identity ---- */
/* Firmware as shown in the PS5 settings, for example "11.60". */
int bfpilot_platform_firmware(char *out, size_t size);
/* Model name, for example "CFI-1216A". */
int bfpilot_platform_model(char *out, size_t size);

/* ---- system menu (SceShellUI), for fullscreen.c ---- */
/* The menu can split its heap at startup. Rank by pages in use, not just
 * reserved capacity. The caller shares one search budget across the parts. */
#define BFPILOT_MENU_PARTS 8
typedef struct {
  uint64_t start, end;
  unsigned resident;
} bfpilot_menu_part_t;
int bfpilot_platform_menu_parts(int pid, bfpilot_menu_part_t *parts);
int bfpilot_platform_menu_read(int pid, uint64_t address, void *out, size_t size);
typedef struct {
  uint64_t address;
  uint8_t size, from[2], to[2];
} bfpilot_menu_change_t;
/* Pauses the menu for a few milliseconds and changes all of list, or nothing
 * when any place no longer holds its old bytes (-ESTALE). */
int bfpilot_platform_menu_change(int pid, const bfpilot_menu_change_t *list, int count);
/* Opens a system link, as the menu itself does, for the user on the TV. */
int bfpilot_platform_open_uri(const char *uri);
/* Shows the home screen. Waits at most a second, so a hanging system call
 * cannot keep BFpilot from exiting. */
void bfpilot_platform_go_home(void);

/* ---- internal SSD ---- */
/* Grows an empty file on the console's internal SSD filesystem. Nonzero when
 * refused, or when this firmware does not offer it (-ENOENT). */
int bfpilot_platform_grow_file(int fd, int64_t length);

/* ---- processes ---- */
typedef struct bfpilot_proc {
  int pid;
  int ppid;
  unsigned uid;
  uint64_t started_us;
  uint64_t rss_bytes;
  char name[24];
} bfpilot_proc_t;

/* Fills up to max entries; returns the count (>= 0) or a negative errno. */
int bfpilot_platform_processes(bfpilot_proc_t *out, int max);
int bfpilot_platform_signal(int pid, int sig);
/* 1 alive, 0 gone, negative errno when unknown. */
int bfpilot_platform_alive(int pid);

/* ---- boot identity ---- */
/* kern.boottime: identical for every BFpilot start within one console boot. */
int bfpilot_platform_boot_time(int64_t *sec, int64_t *usec);

/* ---- titles (through the PKG worker, which holds installer identity) ---- */
enum { BFPILOT_UNINSTALL_APP = 1, BFPILOT_UNINSTALL_PATCH, BFPILOT_UNINSTALL_ADDCONT };
/* Asks the console to uninstall. *sony_rc receives the AppInstUtil result.
 * Returns 0 when the console accepted the request (removal then continues
 * in the background), -EREMOTEIO when it refused (see *sony_rc). */
int bfpilot_platform_uninstall(int kind, const char *title_id, const char *label,
                               int *sony_rc, char *message, size_t message_size);
