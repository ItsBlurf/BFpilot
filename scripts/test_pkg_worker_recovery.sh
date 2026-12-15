#!/usr/bin/env bash
# Host test for the PKG worker (Linux): real worker and client, fake AppInst.
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cc=${CC:-clang}
dir=$(mktemp -d); trap 'rm -rf "$dir"' EXIT
mkdir -p "$dir/stub/ps5" "$dir/stub/sys" "$dir/build/internal"
echo x > "$dir/build/internal/bfpilot-pkg-worker.elf"
cat > "$dir/stub/ps5/kernel.h" <<'H'
#pragma once
#include <stdint.h>
#include <sys/types.h>
static uint64_t stub_authid;
static inline uint32_t kernel_get_fw_version(void) { return 0x12000000; }
static inline intptr_t kernel_get_proc(pid_t p) { (void)p; return 1; }
static inline intptr_t kernel_get_root_vnode(void) { return 1; }
#define STUB(name, type) static inline int name(pid_t p, type v) { (void)p; (void)v; return 0; }
STUB(kernel_set_ucred_uid, int) STUB(kernel_set_ucred_ruid, int) STUB(kernel_set_ucred_svuid, int)
STUB(kernel_set_ucred_rgid, int) STUB(kernel_set_ucred_svgid, int)
STUB(kernel_set_proc_rootdir, intptr_t) STUB(kernel_set_proc_jaildir, intptr_t)
STUB(kernel_set_ucred_caps, uint8_t *) STUB(kernel_set_ucred_attrs, uint8_t *)
static inline int kernel_set_ucred_authid(pid_t p, uint64_t v) { (void)p; stub_authid = v; return 0; }
static inline uint64_t kernel_get_ucred_authid(pid_t p) { (void)p; return stub_authid; }
H
cat > "$dir/stub/ps5/payload.h" <<'H'
#pragma once
#include <unistd.h>
#define payload_exit(code) _exit(code)
H
cat > "$dir/stub/sys/sysctl.h" <<'H'
#pragma once
static inline int sysctlbyname(const char *n, void *o, size_t *l, void *w, size_t s) { (void)n;(void)o;(void)l;(void)w;(void)s; return -1; }
H
cat > "$dir/appinst.c" <<'C'
#include <string.h>
#include <unistd.h>
#include "appinst_pkg_abi.h"
int sceAppInstUtilInitialize(void) { usleep(200000); return 0; }
int sceAppInstUtilInstallByPackage(const appinst_metadata_t *m, appinst_pkg_info_t *i, appinst_playgo_info_t *p) {
  (void)i; (void)p;
  if(strstr(m->uri, "hang")) for(;;) pause();
  if(strstr(m->uri, "slow")) sleep(4);
  return strstr(m->uri, "reject") ? (int)0x80990015 : 0;
}
C
cd "$dir"
flags=(-std=gnu11 -Wall -Wextra -Werror -Istub -I"$here/src")
"$cc" "${flags[@]}" "$here/src/pkg_worker_main.c" appinst.c -o worker -lpthread
"$cc" "${flags[@]}" -DPKG_WORKER_CONTROL_TIMEOUT_SECONDS=1 -DPKG_WORKER_INSTALL_TIMEOUT_SECONDS=2 \
  -DPKG_WORKER_BUSY_GRACE_SECONDS=4 "$here/scripts/test_pkg_worker_recovery.c" -o client
./client ./worker
