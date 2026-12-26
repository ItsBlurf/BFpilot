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

# The real journal and dispatcher with a simulated decoder and failing I/O.
for c in archive_batch_codec archive_batch_store fs_at; do
  gcc $flags -fsanitize=address,undefined -c "src/$c.c" -o "$t/$c.o"
done
g++ -std=c++11 -O1 -g -Wall -Wextra -Werror -Isrc -fsanitize=address,undefined \
  "-DBFPILOT_ARCHIVE_DIR=\"$t/archive-runtime\"" scripts/test_archive_batch_runtime.cpp \
  "$t/archive_batch_codec.o" "$t/archive_batch_store.o" "$t/fs_at.o" \
  -Wl,--wrap=fsync -pthread -o "$t/archive-test"
"$t/archive-test"
if [[ $(id -u) == 0 ]]; then bash scripts/test_archive_restart.sh; fi

gcc $flags -fsanitize=address,undefined scripts/test_pkg_source_http.c -o "$t/source-http"
"$t/source-http"

bash scripts/test_sdk_errors.sh

# The browser needs a durable receipt before sending even a small file.
gcc $flags -DBFPILOT_HOST_BUILD=1 -Iscripts/host/shim -ffunction-sections -fdata-sections \
  -fsanitize=address,undefined scripts/test_upload_recovery.c src/fs_at.c src/path_ops.c \
  src/url_codec.c "$t/Sha256.o" "$t/Sha256Opt.o" "$t/CpuArch.o" -pthread \
  -Wl,--gc-sections,--wrap=fsync,--wrap=recv,--wrap=write,--wrap=unlink -o "$t/upload-test"
"$t/upload-test"
