#!/usr/bin/env bash
# PC tests for the memory-saving parts. Needs gcc; run from anywhere.
set -euo pipefail
cd "$(dirname "$0")/.."
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
python3 scripts/pack_blob.py lzma third_party/cacert/cacert.pem "$t/ca.lzma"
lz=third_party/unrar-ps5/lzma2601/C
for c in LzmaDec Sha256 Sha256Opt CpuArch; do gcc -O1 -c $lz/$c.c -o "$t/$c.o"; done
flags="-std=gnu11 -Wall -Wextra -Werror -Wno-alloc-size-larger-than -Wno-use-after-free -O1 -g -D_GNU_SOURCE -Isrc"
wraps=-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free,--wrap=posix_memalign
gcc $flags scripts/test_listener_start.c -o "$t/listener"
"$t/listener" assets-app/param.json
for sanitize in undefined thread; do
  gcc $flags -fsanitize=$sanitize -fno-sanitize-recover=all $wraps scripts/test_memory_parts.c src/large_alloc.c \
    src/packed_blob.c src/json_lite.c "$t"/*.o -Wa,-I"$t" -pthread -o "$t/memory"
  # Thread checks need a fixed address layout on recent kernels.
  TSAN_OPTIONS=allocator_may_return_null=1 setarch "$(uname -m)" -R "$t/memory" "$t/ca.lzma" third_party/cacert/cacert.pem
done
