#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
bin=$(mktemp /tmp/bfpilot-scan-test-XXXXXXXX)
trap 'rm -f -- "$bin"' EXIT
gcc -std=gnu11 -D_GNU_SOURCE -DBFPILOT_HOST_BUILD=1 -Isrc -Iscripts/host/shim \
    -O1 -g -Wno-format-truncation -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    scripts/test_scan_errors.c src/fs_at.c src/json_lite.c src/path_ops.c -pthread -Wl,--gc-sections -o "$bin"
timeout 30 "$bin"
