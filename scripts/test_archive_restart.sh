#!/usr/bin/env bash
# Host test: the state a restart or power cut leaves in the middle of an extraction.
# Runs the real archive thread and helper client. Needs root for private mounts.
set -euo pipefail
cd "$(dirname "$0")/.."
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir -p "$t/shim/sys"; : > "$t/shim/pthread_np.h"; : > "$t/shim/sys/cpuset.h"
lz=third_party/unrar-ps5/lzma2601/C
flags=(-w -g -O1 -D_GNU_SOURCE -DBFPILOT_ARCHIVE_INTEGRATED=1 -I"$t/shim" -Isrc -Ithird_party/miniz -I$lz
  '-DBFPILOT_FULL_ARCHIVE_SOCKET="/system_tmp/bfpilot-7zip.sock"' '-DBFPILOT_FULL_ARCHIVE_LOCK="/system_tmp/bfpilot-7zip.lock"')
for c in src/{archive_batch_codec,archive_batch_store,archive_merge,fs_at,tree_chmod,tree_walk,staging,full_archive_client}.c \
  $lz/{Sha256,Sha256Opt,CpuArch}.c third_party/miniz/{miniz,miniz_tdef,miniz_tinfl}.c; do
  gcc "${flags[@]}" -c "$c" -o "$t/$(basename "$c" .c).o"
done
g++ -std=c++11 "${flags[@]}" scripts/test_archive_restart.cpp "$t"/*.o -pthread -o "$t/test"
cat > "$t/run" <<'I'
set -e
mkdir -p /data /system_tmp
for state in helper reboot other-device published manifest events both; do
  mount -t tmpfs none /data; mount -t tmpfs none /system_tmp
  "$1" $state 2>/dev/null
  umount /data /system_tmp
done
I
unshare --net --mount --pid --fork --mount-proc --kill-child bash "$t/run" "$t/test"
