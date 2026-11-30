#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 3 || $# -gt 4 || ( $1 != ps5 && $1 != host ) ||
      ( $# -eq 4 && $4 != --ftp-stou ) ]]; then
  echo "Usage: bash scripts/build_net_curl.sh ps5|host curl-8.23.0.tar.xz new-build-directory [--ftp-stou]" >&2
  exit 2
fi

target=$1
archive=$(realpath "$2")
work=$(realpath -m "$3")
expected=8dadd7d2536a314f982ad05a651b713f426bf7d02cc2c76cffb9796f2218e6c5
actual=$(sha256sum "$archive")
if [[ ${actual%% *} != "$expected" ]]; then
  echo "curl 8.23.0 archive checksum mismatch" >&2
  exit 1
fi

target_flags=()
if [[ $target == ps5 ]]; then
  : "${PS5_PAYLOAD_SDK:?Set PS5_PAYLOAD_SDK to the selected SDK}"
  sdk=$(realpath "$PS5_PAYLOAD_SDK")
  target_flags=(
    -DCMAKE_SYSTEM_NAME=FreeBSD -DCMAKE_SYSTEM_PROCESSOR=x86_64
    "-DCMAKE_C_COMPILER=$sdk/bin/prospero-clang"
    "-DCMAKE_AR=$sdk/bin/prospero-ar" "-DCMAKE_RANLIB=$sdk/bin/prospero-ranlib"
  )
fi

mkdir -- "$work"
tar -xJf "$archive" -C "$work"
if [[ ${4-} == --ftp-stou ]]; then
  patch_file="$(dirname -- "${BASH_SOURCE[0]}")/curl-8.23.0-ftp-stou.patch"
  patch --batch --fuzz=0 -d "$work/curl-8.23.0" -p1 < "$patch_file"
fi
cmake -S "$work/curl-8.23.0" -B "$work/build" "${target_flags[@]}" \
  -DCMAKE_INSTALL_PREFIX="$work/install" -DCMAKE_BUILD_TYPE=MinSizeRel \
  -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF \
  -DCURL_USE_LIBPSL=OFF -DCURL_USE_LIBSSH2=OFF -DCURL_USE_LIBSSH=OFF -DCURL_USE_GSSAPI=OFF \
  -DCURL_ZLIB=OFF -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DUSE_NGHTTP2=OFF -DUSE_LIBIDN2=OFF \
  -DCURL_DISABLE_LDAP=ON -DCURL_DISABLE_LDAPS=ON -DCURL_DISABLE_DICT=ON -DCURL_DISABLE_TELNET=ON \
  -DCURL_DISABLE_TFTP=ON -DCURL_DISABLE_POP3=ON -DCURL_DISABLE_IMAP=ON -DCURL_DISABLE_SMTP=ON \
  -DCURL_DISABLE_GOPHER=ON -DCURL_DISABLE_MQTT=ON -DCURL_DISABLE_RTSP=ON -DCURL_DISABLE_FILE=ON \
  -DCURL_DISABLE_SMB=ON -DCURL_DISABLE_WEBSOCKETS=ON -DCURL_DISABLE_PROXY=ON -DCURL_ENABLE_SSL=OFF \
  -DCURL_USE_OPENSSL=OFF -DCURL_USE_MBEDTLS=OFF -DENABLE_THREADED_RESOLVER=OFF \
  -DBUILD_LIBCURL_DOCS=OFF -DBUILD_MISC_DOCS=OFF -DBUILD_EXAMPLES=OFF -DENABLE_CURL_MANUAL=OFF
cmake --build "$work/build" --parallel 4
cmake --install "$work/build"
cp "$work/curl-8.23.0/COPYING" "$work/install/COPYING.curl"
sha256sum "$work/install/lib/libcurl.a"
