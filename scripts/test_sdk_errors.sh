#!/usr/bin/env bash
# The PS5 SDK's own openat, dup, unlinkat and similar functions return the error
# number itself and leave errno alone. Run the saved connections with copies
# that behave that way: only the bfpilot_fs_* functions may be used.
set -euo pipefail
src="${1:-$(cd -- "$(dirname -- "$0")/.." && pwd)/src}"
cd -- "$(dirname -- "$0")/.."
work=$(mktemp -d /tmp/bfpilot-sdk-errors.XXXXXXXX)
trap 'rm -rf -- "$work"' EXIT
names=(dup openat fstatat renameat unlinkat futimens)
flags=(-std=gnu11 -U_FORTIFY_SOURCE -D_GNU_SOURCE -DBFPILOT_HOST_BUILD=1 -DBFPILOT_NET_DIR="\"$work/net\"" "-I$src" -Iscripts/host/shim
  -O1 -g -Wno-format-truncation -ffunction-sections -fdata-sections -fsanitize=address,undefined)
cat > "$work/sdk.c" <<'C'
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
static int raw(int result, int before) {
  if(result < 0) { result = errno; errno = before; }
  return result;
}
int sdk_dup(int fd) { int e = errno; return raw(dup(fd), e); }
int sdk_openat(int dir, const char *path, int flags, ...) {
  va_list list; va_start(list, flags); int mode = va_arg(list, int); va_end(list);
  int e = errno; return raw(openat(dir, path, flags, mode), e);
}
int sdk_fstatat(int dir, const char *path, struct stat *st, int flags) { int e = errno; return raw(fstatat(dir, path, st, flags), e); }
int sdk_renameat(int a, const char *from, int b, const char *to) { int e = errno; return raw(renameat(a, from, b, to), e); }
int sdk_unlinkat(int dir, const char *path, int flags) { int e = errno; return raw(unlinkat(dir, path, flags), e); }
/* No connection is made here. */
struct bfpilot_net;
int bfpilot_net_open(const void *config, struct bfpilot_net **net) { (void)config; *net = NULL; return 0; }
void bfpilot_net_close(struct bfpilot_net *net) { (void)net; }
int sdk_futimens(int fd, const struct timespec *times) { int e = errno; return raw(futimens(fd, times), e); }
C
raw=(); for n in "${names[@]}"; do raw+=("-D$n=sdk_$n"); done
objects=()
build() { gcc "${flags[@]}" "${@:3}" -c "$1" -o "$work/$2.o"; objects+=("$work/$2.o"); }
build "$work/sdk.c" sdk
build "$src/net_records.c" net_records "${raw[@]}"
build scripts/test_net_records.c test
for f in fs_at path_ops url_codec; do build "$src/$f.c" "$f"; done
gcc "${flags[@]}" "${objects[@]}" -pthread -Wl,--gc-sections -o "$work/test"
timeout 60 "$work/test"
