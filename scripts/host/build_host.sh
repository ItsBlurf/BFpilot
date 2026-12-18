#!/usr/bin/env bash
# Build BFpilot's real web server for Linux (WSL) with a fake PS5 platform.
# Used only for PC-side tests before any console test. Usage:
#   bash scripts/host/build_host.sh [OUT_DIR]   (default /tmp/bfhost)
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
out="${1:-/tmp/bfhost}"
mkdir -p "$out/obj" "$out/gen/assets" "$out/build/internal" "$out/assets-app"
cd "$out"
# .incbin paths (CA bundle) resolve from the build directory.
ln -sfn "$repo/third_party" "$out/third_party"
# HTTPS: curl + mbedTLS built by scripts/build_net_curl.sh host ... --tls
tls="${BFPILOT_HOST_TLS_PREFIX:-/tmp/bf-host-curl}"
[ -f "$tls/lib/libcurl.a" ] || { echo "missing TLS curl at $tls" >&2; exit 1; }
# Embedded helper ELFs are not used on the host: empty placeholders feed .incbin.
for f in bfpilot-pkg-worker bfpilot-full-archive bf-pkg-source; do : > "build/internal/$f.lzma"; done
python3 "$repo/scripts/pack_blob.py" lzma "$repo/third_party/cacert/cacert.pem" build/internal/cacert.lzma
cp "$repo"/assets-app/* assets-app/ 2>/dev/null || true
for a in "$repo"/assets/*; do
  n=$(basename "$a")
  python3 "$repo/scripts/pack_blob.py" page "$a" "gen/assets/$n.c" --path "$n"
done
cflags=(-std=gnu11 -O1 -g -Wall -Werror -Wno-unused-function -Wno-unused-result -Wno-format-truncation -Wno-stringop-truncation -Wno-misleading-indentation -D_GNU_SOURCE -DBFPILOT_HOST_BUILD=1
  -DBFPILOT_ENABLE_NET_READ=1 -DBFPILOT_ENABLE_REMOTE_PKG=1 -DVERSION_TAG='"bfpilot-v0.5.0-dev.1218"' -DBUILD_VERSION='"v0.5.0-dev.1218-host"'
  '-DBFPILOT_NOTIFY_JOB_MS=bfpilot_fake_notify_ms()' -DBFPILOT_SEARCH_IDLE_S=4 -DBFPILOT_SDK_PATH='"host"' -DBFPILOT_ENABLE_HTTPS=1 -I"$tls/include" -I"$repo/scripts/host/shim" -I"$repo/src"
  -I"$repo/third_party/libsmb2/include" -I"$repo/third_party/yxml")
srcs=(lite_main kernel_guard large_alloc packed_blob boot_marker diag websrv_lite asset fs mime notify search transfer
  archive_batch_codec archive_batch_store archive_merge text_format payload_launch tile_bootstrap
  path_ops tree_chmod tree_walk staging fs_at url_codec full_archive_client smb remote_io remote_walk
  pkg_install pkg_queue_store pkg_file pkg_remote pkg_worker_client pkg_source_client
  pkg_source_codec pkg_source_wire_io net_io net_records
  json_lite https_fetch github_dns extras_util extras_routes payload_catalog payloads processes autoload
  version_compare titles storage packages settings_system app_settings fullscreen)
# NTFS: BFPILOT_HOST_NTFS=path of libbfpilot_slate_ro.a built for Linux
if [ -n "${BFPILOT_HOST_NTFS:-}" ]; then
  cflags+=(-DBFPILOT_ENABLE_NTFS_IMAGE=1); srcs+=(ntfs_image ntfs_mount ntfs_partitions ntfs_routes pkg_source_journal)
fi
# Memory checks: BFPILOT_HOST_SANITIZE=address,undefined
sanitize=(${BFPILOT_HOST_SANITIZE:+-fsanitize=$BFPILOT_HOST_SANITIZE -fno-omit-frame-pointer})
cflags+=("${sanitize[@]}")
extra_srcs=(${BFPILOT_HOST_EXTRA_SRCS:-})
objs=()
for s in "${srcs[@]}" "${extra_srcs[@]}"; do
  gcc "${cflags[@]}" -c "$repo/src/$s.c" -o "obj/$s.o"; objs+=("obj/$s.o")
done
gcc "${cflags[@]}" -c "$repo/third_party/yxml/yxml.c" -o obj/yxml.o; objs+=(obj/yxml.o)
lz="$repo/third_party/unrar-ps5/lzma2601/C"
for s in Sha256 Sha256Opt CpuArch LzmaDec; do
  [ -f "$lz/$s.c" ] || continue
  gcc -O1 -g -D_GNU_SOURCE -c "$lz/$s.c" -o "obj/lz_$s.o"; objs+=("obj/lz_$s.o")
done
for s in miniz miniz_tdef miniz_tinfl; do
  gcc -O1 -g -D_GNU_SOURCE -c "$repo/third_party/miniz/$s.c" -o "obj/$s.o"; objs+=("obj/$s.o")
done
gcc "${cflags[@]}" -c "$repo/scripts/host/platform_fake.c" -o obj/platform_fake.o; objs+=(obj/platform_fake.o)
for g in gen/assets/*.c; do
  o="obj/asset_$(basename "$g" .c).o"; gcc "${cflags[@]}" -Wno-error -c "$g" -o "$o"; objs+=("$o")
done
if [ ! -f "$out/smb/libsmb2.a" ] || [ -n "$(find "$repo/third_party/libsmb2" -newer "$out/smb/libsmb2.a" -name "*.[ch]" -print -quit)" ]; then
  cmake -S "$repo/third_party/libsmb2" -B "$out/smb-build" -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF -DENABLE_EXAMPLES=OFF >/dev/null
  cmake --build "$out/smb-build" -j"$(nproc)" >/dev/null
  mkdir -p "$out/smb"; cp "$(find "$out/smb-build" -name libsmb2.a | head -1)" "$out/smb/libsmb2.a"
fi
wraps=-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free,--wrap=posix_memalign
gcc $wraps "${sanitize[@]}" "${objs[@]}" "$out/smb/libsmb2.a" "$tls/lib/libcurl.a" "$tls/lib/libmbedtls.a" "$tls/lib/libmbedx509.a" "$tls/lib/libmbedcrypto.a" ${BFPILOT_HOST_NTFS:-} -lm -pthread -o "$out/bfpilot-host"
echo "built $out/bfpilot-host"
