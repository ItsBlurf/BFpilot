#!/usr/bin/env bash
# Run the host (Linux) BFpilot server against a fake PS5 tree. Tests only.
#   bash scripts/host/run_host.sh BIN FIXTURE_ROOT [LOG]
# The server sees FIXTURE_ROOT/{data,user,mnt,system_data} at /data, /user,
# /mnt and /system_data through a private mount namespace (needs root, as in WSL).
set -euo pipefail
bin="$1"; fix="$2"; log="${3:-/tmp/bfhost-run.log}"
exec unshare -m --propagation private bash -c '
  set -e
  for d in data user mnt system_data; do
    mkdir -p "/$d"
    mount --rbind "$1/$d" "/$d"
  done
  exec "$2"
' _ "$fix" "$bin" >"$log" 2>&1
