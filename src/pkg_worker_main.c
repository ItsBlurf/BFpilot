/*
 * Private PKG worker embedded inside bfpilot.elf.
 *
 * Sony binds AppInst's IPMI peer identity during Initialize. A long-running
 * file manager cannot reliably become that peer after it has already started
 * serving requests. This tiny, loopback-only worker starts as a fresh elfldr
 * process, acquires the firmware-appropriate identity before Initialize, and
 * performs only serialized InstallByPackage calls. It is a build input, never
 * a separately distributed payload.
 *
 * The call into AppInst can block for a long time. It runs on its own thread so
 * that PING and STOP are still answered and a stuck worker can be replaced.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <unistd.h>

#include <ps5/kernel.h>
#include <ps5/payload.h>
#include "pkg_protocol.h"
#include "appinst_pkg_abi.h"
#include "pkg_worker_uri.h"
#include "firmware.h"

#define PKG_WORKER_PORT 9041
#define PKG_WORKER_PROTOCOL "BFPKG/3"
#define PKG_PATH_CAPACITY 1040
#define INIT_TIMEOUT_SECONDS 10
#define INIT_TIMEOUT_SENTINEL (-0xDEAD)
#define PS5_SHELLCORE_AUTHID UINT64_C(0x3800000000000010)
#define PS5_SYSTEM_INSTALL_AUTHID UINT64_C(0x4801000000000013)

int sceAppInstUtilInitialize(void);
int sceAppInstUtilInstallByPackage(const appinst_metadata_t *,
                                   appinst_pkg_info_t *,
                                   appinst_playgo_info_t *);

static atomic_int g_init_done;
static atomic_int g_init_rc = INIT_TIMEOUT_SENTINEL;

static void *
initialize_appinst(void *unused) {
  (void)unused;
  atomic_store_explicit(&g_init_rc, sceAppInstUtilInitialize(),
                        memory_order_relaxed);
  atomic_store_explicit(&g_init_done, 1, memory_order_release);
  return NULL;
}

static int
start_appinst_initialize(void) {
  pthread_t thread;
  atomic_store_explicit(&g_init_done, 0, memory_order_relaxed);
  atomic_store_explicit(&g_init_rc, INIT_TIMEOUT_SENTINEL,
                        memory_order_relaxed);
  int rc = pthread_create(&thread, NULL, initialize_appinst, NULL);
  if(rc != 0) {
    atomic_store_explicit(&g_init_rc, -rc, memory_order_relaxed);
    atomic_store_explicit(&g_init_done, 1, memory_order_release);
    return -rc;
  }
  (void)pthread_detach(thread);
  return 0;
}

static int
appinst_init_status(void) {
  if(!atomic_load_explicit(&g_init_done, memory_order_acquire)) {
    return INIT_TIMEOUT_SENTINEL;
  }
  return atomic_load_explicit(&g_init_rc, memory_order_relaxed);
}

static int
wait_for_appinst_initialize(unsigned int seconds) {
  const unsigned int attempts = seconds * 10;
  for(unsigned int attempt = 0; attempt < attempts; attempt++) {
    if(atomic_load_explicit(&g_init_done, memory_order_acquire)) {
      return atomic_load_explicit(&g_init_rc, memory_order_relaxed);
    }
    usleep(100000);
  }
  return appinst_init_status();
}

static int
parse_firmware_major(const char *version) {
  if(!version) return 0;
  const char *release = strstr(version, "releases/");
  if(!release) release = strstr(version, "release/");
  if(!release) release = strstr(version, "releng/");
  if(release) {
    release = strchr(release, '/');
    if(release) {
      int major = 0;
      int digits = 0;
      release++;
      while(*release >= '0' && *release <= '9') {
        major = major * 10 + (*release++ - '0');
        digits++;
      }
      if(digits && major > 0 && major < 100) return major;
    }
  }

  const char *scan = version;
  if(!strncmp(scan, "FreeBSD 11.0", 12)) scan += 12;
  while(*scan) {
    if(*scan < '0' || *scan > '9') {
      scan++;
      continue;
    }
    int major = 0;
    int digits = 0;
    const char *end = scan;
    while(*end >= '0' && *end <= '9') {
      major = major * 10 + (*end++ - '0');
      digits++;
    }
    if(digits > 0 && digits <= 2 && major > 0 && major < 100 &&
       end[0] == '.' && end[1] >= '0' && end[1] <= '9' &&
       end[2] >= '0' && end[2] <= '9' &&
       (end[3] < '0' || end[3] > '9')) return major;
    scan = end;
  }
  return 0;
}

static int
firmware_major(void) {
  int major = bfpilot_firmware_major_from_sdk(kernel_get_fw_version());
  if(major) return major;
  char version[256];
  size_t size = sizeof(version) - 1;
  if(sysctlbyname("kern.version", version, &size, NULL, 0) != 0) return 0;
  if(size >= sizeof(version)) size = sizeof(version) - 1;
  version[size] = 0;
  return parse_firmware_major(version);
}

static int
acquire_install_identity(int major) {
  pid_t pid = getpid();
  if(pid <= 0 || !kernel_get_proc(pid)) return -1;
  int rc = 0;
  if(kernel_set_ucred_uid(pid, 0) != 0) rc = -1;
  if(kernel_set_ucred_ruid(pid, 0) != 0) rc = -1;
  if(kernel_set_ucred_svuid(pid, 0) != 0) rc = -1;
  if(kernel_set_ucred_rgid(pid, 0) != 0) rc = -1;
  if(kernel_set_ucred_svgid(pid, 0) != 0) rc = -1;

  intptr_t root = kernel_get_root_vnode();
  if(!root || kernel_set_proc_rootdir(pid, root) != 0 ||
     kernel_set_proc_jaildir(pid, root) != 0) rc = -1;

  uint64_t target = major >= 11 ? PS5_SYSTEM_INSTALL_AUTHID
                                : PS5_SHELLCORE_AUTHID;
  if(kernel_set_ucred_authid(pid, target) != 0 ||
     kernel_get_ucred_authid(pid) != target) rc = -1;

  uint8_t caps[16];
  uint8_t attrs[32];
  memset(caps, 0xff, sizeof(caps));
  memset(attrs, 0, sizeof(attrs));
  attrs[0] = 0x80;
  if(kernel_set_ucred_caps(pid, caps) != 0 ||
     kernel_set_ucred_attrs(pid, attrs) != 0) rc = -1;
  return rc;
}

static int
send_all(int fd, const char *data) {
  size_t size = strlen(data);
  size_t offset = 0;
  while(offset < size) {
    ssize_t sent = send(fd, data + offset, size - offset, 0);
    if(sent < 0 && errno == EINTR) continue;
    if(sent <= 0) return -1;
    offset += (size_t)sent;
  }
  return 0;
}

static int
path_is_safe(const char *path) {
  if(!path || path[0] != '/' || strlen(path) >= PKG_PATH_CAPACITY) return 0;
  if(strstr(path, "/../") || strstr(path, "/..\\")) return 0;
  size_t length = strlen(path);
  if(length >= 2 && path[length - 1] == '.' && path[length - 2] == '.') {
    return 0;
  }
  const char *extension = strrchr(path, '.');
  return extension && !strcasecmp(extension, ".pkg");
}

static int
map_install_path(const char *path, char *output, size_t output_size) {
  int length = !strncmp(path, "/data/", 6)
      ? snprintf(output, output_size, "/user%s", path)
      : snprintf(output, output_size, "%s", path);
  return length < 0 || (size_t)length >= output_size ? -1 : 0;
}

static int
install_metadata(const char *uri, const char *cid, const char *name,
                   char content_id[48]) {
  appinst_pkg_info_t pkg_info;
  appinst_playgo_info_t playgo;
  memset(&pkg_info, 0, sizeof(pkg_info));
  memset(&playgo, 0, sizeof(playgo));
  appinst_metadata_t metadata = {
      .uri = uri,
      .ex_uri = "",
      .playgo_scenario_id = "",
      .content_id = cid,
      .content_name = name,
      .icon_url = "",
      .slot = 0,
      .is_playgo_enabled = 0,
  };
  int rc = sceAppInstUtilInstallByPackage(&metadata, &pkg_info, &playgo);
  pkg_info.content_id[sizeof(pkg_info.content_id) - 1] = 0;
  snprintf(content_id, 48, "%s", pkg_info.content_id);
  return rc;
}
static int
install_package(const char *path, char content_id[48]) {
  char install_path[PKG_PATH_CAPACITY];
  if(!path_is_safe(path) ||
     map_install_path(path, install_path, sizeof(install_path)) != 0)
    return -EINVAL;
  return install_metadata(install_path, "", "", content_id);
}
static int
install_uri(char *text, char content_id[48]) {
  char *uri, *cid, *name;
  if (!bfpilot_pkg_parse_uri_request(text, &uri, &cid, &name)) return -EINVAL;
  return install_metadata(uri, cid, name, content_id);
}

/* One install at a time; g_install_busy guards g_install_request. */
static atomic_int g_install_busy;
static char g_install_request[PKG_PATH_CAPACITY + 32];

static void
run_install(int client) {
  char response[160];
  int init_rc = wait_for_appinst_initialize(INIT_TIMEOUT_SECONDS);
  if(init_rc != 0) {
    snprintf(response, sizeof(response), "ERR INIT 0x%08X", (unsigned)init_rc);
  } else {
    char content_id[48] = {0};
    int rc = !strncmp(g_install_request, "INSTALLURL ", 11)
        ? install_uri(g_install_request + 11, content_id)
        : install_package(g_install_request + 8, content_id);
    if(rc == 0) {
      snprintf(response, sizeof(response), "OK INSTALL %.47s", content_id);
    } else {
      snprintf(response, sizeof(response), "ERR INSTALL 0x%08X", (unsigned)rc);
    }
  }
  /* Free the slot first: the client may send its next command right away. */
  atomic_store(&g_install_busy, 0);
  (void)send_all(client, response);
  close(client);
}

static void *
install_thread(void *argument) {
  run_install((int)(intptr_t)argument);
  return NULL;
}

/* Takes ownership of the client socket. */
static void
start_install(int client, const char *request) {
  int expected = 0;
  if(!atomic_compare_exchange_strong(&g_install_busy, &expected, 1)) {
    (void)send_all(client, "ERR BUSY");
    close(client);
    return;
  }
  snprintf(g_install_request, sizeof(g_install_request), "%s", request);
  pthread_t thread;
  if(pthread_create(&thread, NULL, install_thread,
                    (void *)(intptr_t)client) == 0) {
    (void)pthread_detach(thread);
  } else {
    run_install(client);
  }
}

int
main(void) {
  signal(SIGPIPE, SIG_IGN);
  int major = firmware_major();
  int identity_rc = -1;
  for(int attempt = 0; attempt < 20 && identity_rc != 0; attempt++) {
    identity_rc = acquire_install_identity(major);
    if(identity_rc != 0) usleep(250000);
  }

  if(identity_rc == 0) {
    (void)start_appinst_initialize();
  } else {
    atomic_store_explicit(&g_init_rc, -ENOTSUP, memory_order_relaxed);
    atomic_store_explicit(&g_init_done, 1, memory_order_release);
  }
  int server = socket(AF_INET, SOCK_STREAM, 0);
  if(server < 0) {
    payload_exit(0);
    return 0;
  }
  int reuse = 1;
  (void)setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
  struct sockaddr_in address;
  memset(&address, 0, sizeof(address));
  address.sin_family = AF_INET;
  address.sin_port = htons(PKG_WORKER_PORT);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if(bind(server, (struct sockaddr *)&address, sizeof(address)) != 0 ||
     listen(server, 2) != 0) {
    close(server);
    payload_exit(0);
    return 0;
  }

  int stop = 0;
  while(!stop) {
    int client = accept(server, NULL, NULL);
    if(client < 0) {
      if(errno == EINTR) continue;
      break;
    }
    struct timeval timeout = {.tv_sec = 20, .tv_usec = 0};
    (void)setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                     sizeof(timeout));
    (void)setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout,
                     sizeof(timeout));
    char request[PKG_PATH_CAPACITY + 32];
    int read_rc = bfpilot_pkg_read_request(client, request, sizeof(request));
    if(read_rc == 0) {
      char response[160];
      if(!strcmp(request, "PING")) {
        int init_rc = appinst_init_status();
        snprintf(response, sizeof(response),
                 "READY %s fw=%d init=0x%08X identity=%d busy=%d",
                 PKG_WORKER_PROTOCOL, major, (unsigned)init_rc, identity_rc,
                 atomic_load(&g_install_busy));
      } else if(!strcmp(request, "STOP")) {
        snprintf(response, sizeof(response), "OK STOP");
        stop = 1;
      } else if(!strncmp(request, "INSTALL ", 8) || !strncmp(request, "INSTALLURL ", 11)) {
        start_install(client, request);
        continue;
      } else {
        snprintf(response, sizeof(response), "ERR PROTOCOL");
      }
      (void)send_all(client, response);
    } else {
      (void)send_all(client, "ERR PROTOCOL");
    }
    close(client);
  }
  close(server);
  payload_exit(0);
  return 0;
}
