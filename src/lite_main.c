/*
 * BFpilot - minimal PS5 browser file manager payload.
 *
 * Runtime surface is intentionally small: one HTTP file-manager server and
 * an on-demand private AppInst worker embedded in the same distributed ELF.
 */

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>


#include "appinst_direct.h"
#include "boot_marker.h"
#include "diag.h"
#include "listener_start.h"
#include "notify.h"
#include "paths.h"
#include "search.h"
#include "tile_bootstrap.h"
#include "extras_routes.h"
#include "kernel_guard.h"
#include "payload_launch.h"
#include "transfer.h"
#include "version.h"
#include "websrv.h"

#define BFPILOT_RELOAD_TOKEN "bs5fm-local-reload"

#ifndef BFPILOT_WEB_PORT
#define BFPILOT_WEB_PORT BFPILOT_DEFAULT_WEB_PORT
#endif

#define BFPILOT_LAST_DEFAULT_WEB_PORT 5912

#ifndef BFPILOT_PAYLOAD_NAME
#define BFPILOT_PAYLOAD_NAME "bfpilot"
#endif

#ifndef BFPILOT_DEBUG_NOTIFICATIONS
#define BFPILOT_DEBUG_NOTIFICATIONS 0
#endif

#ifndef BFPILOT_ENABLE_INTEGRATED_ARCHIVE
#define BFPILOT_ENABLE_INTEGRATED_ARCHIVE 0
#endif

#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
#include "archive_worker.h"
#include "full_archive_client.h"
#endif

static void
detect_lan_ip(char *out, size_t out_size) {
  struct ifaddrs *ifaddr = NULL;

  snprintf(out, out_size, "<PS5_IP>");
  if(getifaddrs(&ifaddr) != 0) return;

  for(struct ifaddrs *ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
    if(!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
    if(ifa->ifa_flags & IFF_LOOPBACK) continue;

    struct sockaddr_in *sa = (struct sockaddr_in *)ifa->ifa_addr;
    const char *ip = inet_ntop(AF_INET, &sa->sin_addr, out, out_size);
    if(ip && strncmp(out, "169.254.", 8) != 0) {
      freeifaddrs(ifaddr);
      return;
    }
  }

  freeifaddrs(ifaddr);
  snprintf(out, out_size, "<PS5_IP>");
}


typedef struct ready_state {
  char ip[64];
  int started;
  unsigned short port;
} ready_state_t;


static void
debug_notify(const char *title, const char *message) {
#if BFPILOT_DEBUG_NOTIFICATIONS
  bfpilot_notify(title, message);
#else
  (void)title;
  (void)message;
#endif
}


static unsigned short
parse_port_value(const char *value, unsigned short fallback) {
  if(!value || !value[0]) return fallback;
  char *end = NULL;
  long port = strtol(value, &end, 10);
  if(!end || *end != 0 || port < 1 || port > 65535) {
    return fallback;
  }
  return (unsigned short)port;
}


static unsigned short
runtime_port_requested(int argc, char **argv, int *explicit_port) {
  unsigned short port = BFPILOT_WEB_PORT;

  for(int i = 1; i < argc; i++) {
    if(!argv || !argv[i]) continue;
    if(!strcmp(argv[i], "--port")) {
      *explicit_port = 1;
      if(i + 1 < argc) port = parse_port_value(argv[++i], port);
    } else if(!strncmp(argv[i], "--port=", 7)) {
      *explicit_port = 1;
      port = parse_port_value(argv[i] + 7, port);
    }
  }

  return port;
}

static int
local_http_get(unsigned short port, const char *path, char *out,
               size_t out_size) {
  if(out_size == 0) return -1;
  out[0] = 0;

  int fd = bfpilot_connect_loopback(port, 1000);
  if(fd < 0) return -1;

  struct timeval timeout;
  timeout.tv_sec = 1;
  timeout.tv_usec = 0;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

  char request[256];
  int n = snprintf(request, sizeof(request),
                   "GET %s HTTP/1.1\r\n"
                   "Host: 127.0.0.1:%u\r\n"
                   "Connection: close\r\n"
                   "\r\n",
                   path, (unsigned int)port);
  if(n < 0 || (size_t)n >= sizeof(request) ||
     websrv_write_all(fd, request, (size_t)n) != 0) {
    close(fd);
    return -1;
  }

  size_t used = 0;
  while(used + 1 < out_size) {
    ssize_t r = recv(fd, out + used, out_size - used - 1, 0);
    if(r < 0) {
      if(errno == EINTR) continue;
      break;
    }
    if(r == 0) break;
    used += (size_t)r;
  }
  out[used] = 0;
  close(fd);

  return used > 0 ? 0 : -1;
}


static long
json_long_field(const char *json, const char *field) {
  char needle[64];
  snprintf(needle, sizeof(needle), "\"%s\":", field);

  const char *p = strstr(json ? json : "", needle);
  if(!p) return -1;
  p += strlen(needle);
  while(*p == ' ' || *p == '\t') p++;

  char *end = NULL;
  long value = strtol(p, &end, 10);
  return end && end != p ? value : -1;
}


/* Reinjection handoff — restored to v0.3.8 behavior (do not gate on search). */
static int
old_server_busy(unsigned short port) {
  char response[2048];
  if(local_http_get(port, "/api/status", response, sizeof(response)) == 0 &&
     (strstr(response, "\"tileBusy\":true") != NULL ||
      strstr(response, "\"pkgBusy\":true") != NULL ||
      strstr(response, "\"fileJobBusy\":true") != NULL)) {
    return 1;
  }
  if(local_http_get(port, "/api/fs/job/status", response,
                    sizeof(response)) != 0) {
    return 0;
  }
  if(strstr(response, "\"busy\":true") != NULL) return 1;
  if(local_http_get(port, "/api/fs/archive/status", response,
                    sizeof(response)) != 0) {
    return 0;
  }
  if(strstr(response, "\"state\":\"running\"") != NULL ||
     strstr(response, "\"state\":\"finalizing\"") != NULL ||
     strstr(response, "\"state\":\"starting\"") != NULL) return 1;
  if(local_http_get(port, "/api/fs/pkg/status", response,
                    sizeof(response)) == 0 &&
     strstr(response, "\"busy\":true") != NULL) return 1;
  return 0;
}


static int
wait_for_old_server_down(unsigned short port) {
  for(int i = 0; i < 30; i++) {
    if(bfpilot_loopback_listener_absent(port)) return 1;
    usleep(100000);
  }
  return 0;
}


static int
handoff_existing_server(unsigned short port) {
  char response[2048];
  if(local_http_get(port, "/api/status", response, sizeof(response)) != 0) {
    return 0;
  }
  const char *body = strstr(response, "\r\n\r\n");
  if(!body || !strstr(response, "200 OK") ||
     (!strstr(body, "\"name\":\"BFpilot\"") &&
      !strstr(body, "\"name\":\"BS5FileManager\""))) {
    bfpilot_log("handoff: port %u belongs to a different service; leaving it "
                "running", (unsigned int)port);
    return 0;
  }

  long old_pid = json_long_field(body, "pid");
  long reported_port = json_long_field(body, "port");
  if(old_pid <= 0 || (reported_port > 0 && reported_port != port)) {
    bfpilot_log("handoff: invalid peer identity on port %u", (unsigned int)port);
    return -1;
  }
  bfpilot_log("handoff: existing BFpilot-compatible server pid=%ld port=%u",
              old_pid, (unsigned int)port);
  if(old_pid == (long)getpid()) {
    return 0;
  }
  bfpilot_notify("BFpilot reload: old server detected", "Attempting clean shutdown");

  if(old_server_busy(port)) {
    bfpilot_notify("BFpilot reload blocked",
                   "Old file operation is still running");
    bfpilot_log("handoff: blocked because old file job is busy");
    return -1;
  }

  snprintf(response, sizeof(response),
           "/api/control/shutdown?token=%s", BFPILOT_RELOAD_TOKEN);
  char shutdown_response[512];
  int accepted = 0;
  /* An open browser page can have a short request in flight: ask again. */
  for(int attempt = 0; attempt < 12 && !accepted; attempt++) {
    if(attempt) usleep(300000);
    if(local_http_get(port, response, shutdown_response,
                      sizeof(shutdown_response)) != 0) {
      /* The answer can be lost while the old server closes. */
      accepted = bfpilot_loopback_listener_absent(port);
      continue;
    }
    accepted = strstr(shutdown_response, "200 OK") &&
               strstr(shutdown_response, "\"ok\":true");
  }
  if(accepted && wait_for_old_server_down(port)) {
    bfpilot_notify("BFpilot reloaded", "Old listener stopped cleanly");
    bfpilot_log("handoff: old listener stopped cleanly");
    return 1;
  }

  bfpilot_notify("BFpilot reload blocked",
                 "Old listener did not stop cleanly");
  bfpilot_log("handoff: old listener did not accept clean shutdown; not "
              "sending signals");
  return -1;
}


static void
on_web_ready(unsigned short port, void *arg) {
  ready_state_t *state = arg;
  state->port = port;
  char url[128];

  snprintf(url, sizeof(url), "Open http://%s:%u/",
           state->ip, (unsigned int)port);

  bfpilot_checkpoint("web server ready");
  bfpilot_log("web ui ready http://%s:%u/", state->ip, (unsigned int)port);

  if(!state->started) {
    bfpilot_notify("BFpilot started", url);
    state->started = 1;
    bfpilot_extras_start();
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
    int archive_daemon_rc = bfpilot_archive_start_daemon();
    bfpilot_log("archive daemon start rc=%d", archive_daemon_rc);
#endif
  }

  /* Run direct AppInst work only after the file manager is already ready. */
  bfpilot_tile_bootstrap_try(port);

  debug_notify("BFpilot debug", "web server ready");
}


int
main(int argc, char **argv) {
  int kernel_guard_rc = bfpilot_kernel_guard_init();
  umask(0);
  bfpilot_boot_marker(BFPILOT_PAYLOAD_NAME, BFPILOT_BUILD_MODE);
  bfpilot_diag_init();
  bfpilot_diag_install_signal_handlers();
  bfpilot_checkpoint("process start");
  bfpilot_log("build version tag=%s build=%s mode=%s",
              VERSION_TAG, BUILD_VERSION, BFPILOT_BUILD_MODE);
  bfpilot_log("PID=%ld", (long)getpid());
  bfpilot_log("kernel pipe released at start rc=%d", kernel_guard_rc);
  bfpilot_log("argv argc=%d", argc);
  for(int i = 0; i < argc; i++) {
    bfpilot_log("argv[%d]=%s", i, argv && argv[i] ? argv[i] : "(null)");
  }
  bfpilot_log("PS5 SDK build path=%s", BFPILOT_SDK_PATH);
  bfpilot_log("diagnostic paths log=%s crash=%s data_dir=%s",
              BFPILOT_LOG_PATH, BFPILOT_CRASH_LOG_PATH, BFPILOT_DATA_DIR);

  ready_state_t ready;
  memset(&ready, 0, sizeof(ready));
  detect_lan_ip(ready.ip, sizeof(ready.ip));
  int explicit_port = 0;
  ready.port = runtime_port_requested(argc, argv, &explicit_port);
  unsigned short last_port = !explicit_port && ready.port == BFPILOT_DEFAULT_WEB_PORT
      ? BFPILOT_LAST_DEFAULT_WEB_PORT : ready.port;
  bfpilot_log("runtime web_port=%u", (unsigned int)ready.port);
  bfpilot_log("runtime architecture=single_distribution_elf "
              "appinst=direct_tile+embedded_pkg_worker archive=integrated");

  puts(".----------------------------------------------.");
  puts("|  BFpilot                                     |");
  printf("|  %-18s  browser file manager        |\n", VERSION_TAG);
  puts("'----------------------------------------------'");
  puts("");
  puts("  active: all-in-one web file manager");
  printf("  mode: %s\n", BFPILOT_BUILD_MODE);
  puts("  scope: browse, upload, download, copy, move, delete, rename, mkdir");
#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
  puts("  archive: integrated extractor enabled; no worker injection required");
#else
  puts("  archive: disabled in this custom lite build");
#endif
  puts("  ps5 app: integrated Media tile installer");
  puts("  packages: integrated local PKG submission");
  puts("  payloads: double-click .elf/.bin to load via elfldr :9021");
  printf("  data dir: %s (only)\n", BFPILOT_DATA_DIR);
  printf("  preferred port: %u\n", (unsigned int)ready.port);
  puts("  inject/deploy port: 9021");
  puts("");

  signal(SIGPIPE, SIG_IGN);
  signal(SIGCHLD, SIG_IGN);

#if BFPILOT_DEBUG_NOTIFICATIONS
  int notification_rc = bfpilot_notify_test();
  bfpilot_diag_set_notification_rc(notification_rc);
  bfpilot_log("notification test rc=0x%08x", notification_rc);
#else
  bfpilot_diag_set_notification_rc(BFPILOT_DIAG_SKIPPED);
  bfpilot_log("notification test rc=skipped");
#endif

  bfpilot_diag_set_service_rcs(BFPILOT_DIAG_SKIPPED, BFPILOT_DIAG_SKIPPED);
  bfpilot_diag_set_launcher_status("starting", BFPILOT_DIAG_SKIPPED);
  bfpilot_log("sceNetCtlInit rc=skipped");
  bfpilot_log("sceUserServiceInitialize rc=skipped");
  bfpilot_log("direct AppInst tile check will start after the HTTP listener is ready");

  bfpilot_checkpoint("handoff check");
  debug_notify("BFpilot debug", "handoff check");
  int handoff_status = 0;
  for(unsigned int port = ready.port; port <= last_port; port++) {
    handoff_status = handoff_existing_server((unsigned short)port);
    if(handoff_status) break;
  }
  bfpilot_log("handoff_existing_server rc=%d", handoff_status);
  if(handoff_status < 0) {
    bfpilot_checkpoint("handoff blocked");
    puts("  reload: old listener still active; exiting this injection");
    bfpilot_process_exit(0);
    return 0;
  }

  int owner = bfpilot_listener_lock(BFPILOT_DATA_DIR "/.listener-owner", 150);
  if(owner < 0) {
    bfpilot_log("listener ownership unavailable rc=%d", owner);
    bfpilot_notify("BFpilot could not start", "Another BFpilot instance may still be running");
    bfpilot_process_exit(0);
    return 0;
  }
  transfer_recover_stale_stages();

  while(1) {
    bfpilot_checkpoint("web listen starting");
    int rc = websrv_listen(ready.port, ready.started ? ready.port : last_port,
                            on_web_ready, &ready);
    bfpilot_log("websrv_listen returned rc=%d", rc);
    if(websrv_exit_requested()) {
      bfpilot_checkpoint("web shutdown requested");
      puts("  web ui: shutdown requested");
      break;
    }
    if(!ready.started) {
      char msg[128];
      snprintf(msg, sizeof(msg), "Ports %u-%u: error %d",
               (unsigned int)ready.port, (unsigned int)last_port, -rc);
      bfpilot_notify("BFpilot could not start", msg);
      close(owner);
      bfpilot_process_exit(0);
      return 0;
    }
    sleep(rc == -EADDRINUSE || rc == -EACCES ? 5 : 2);
  }

#if BFPILOT_ENABLE_INTEGRATED_ARCHIVE
  int daemon_stop_rc = bfpilot_archive_stop_daemon();
  bfpilot_log("archive daemon stop rc=%d", daemon_stop_rc);
  if(!daemon_stop_rc && !transfer_archive_busy()) {
    int archive_service_stop_rc = bfpilot_full_archive_stop();
    bfpilot_log("full archive service stop rc=%d", archive_service_stop_rc);
  } else {
    bfpilot_log("full archive service stop skipped: daemon or archive still busy");
  }
#endif
  int pkg_worker_stop_rc = bfpilot_pkg_worker_stop();
  bfpilot_log("pkg worker stop rc=%d", pkg_worker_stop_rc);
  bfpilot_search_shutdown();
  bfpilot_checkpoint("shutdown cleanup returned");
  int launch_rc = bfpilot_launch_finish_for_exit(12000);
  if(launch_rc) bfpilot_log("exit: a launch was still being sent rc=%d", launch_rc);
  close(owner);
  bfpilot_process_exit(0);
  return 0;
}
