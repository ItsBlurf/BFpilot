#!/usr/bin/env bash
# Run after a normal host build. Replace allocator with a deterministic failure.
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
out="${1:-/tmp/bfhost}"
tls="${BFPILOT_HOST_TLS_PREFIX:-/tmp/bf-host-curl}"
objects=()
for obj in "$out"/obj/*.o; do
  if [[ "$obj" != */large_alloc.o ]]; then objects+=("$obj"); fi
done
gcc -Wall -Werror -I"$repo/src" "$repo/scripts/host/test_lifecycle.c" \
  -Wl,--wrap=main,--wrap=calloc,--wrap=bfpilot_log,--wrap=connect \
  "${objects[@]}" "$out/smb/libsmb2.a" "$tls"/lib/lib{curl,mbedtls,mbedx509,mbedcrypto}.a \
  -pthread -o "$out/test_lifecycle"
timeout 10 "$out/test_lifecycle"
