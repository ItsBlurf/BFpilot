/*
 * Fake PS5 platform for the host (Linux) build of BFpilot. Tests only.
 * State lives under $BFPILOT_FAKE_DIR (default /tmp/bfhost-fake) so test
 * runners can script it and read what BFpilot did.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>

#include "appinst_direct.h"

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
  if (name && !strcmp(name, "kern.version") && oldp && oldlenp) {
    const char *v = "FreeBSD 11.0 host-fake 11.60";
    size_t n = strlen(v) + 1;
    if (*oldlenp < n) { errno = ENOMEM; return -1; }
    memcpy(oldp, v, n); *oldlenp = n; return 0;
  }
  errno = ENOENT;
  return -1;
}

int bfpilot_appinst_install_tile(unsigned short port, bfpilot_appinst_result_t *result) {
  (void)port; if (result) memset(result, 0, sizeof(*result));
  return 0;
}
int bfpilot_appinst_busy(void) { return 0; }
int bfpilot_appinst_firmware_major(void) { return 11; }
