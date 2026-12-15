#!/usr/bin/env bash
set -euo pipefail

usage() {
  echo "Usage: bash scripts/build_net_curl.sh ps5|host curl-8.23.0.tar.xz new-build-directory [--ftp-stou] [--tls mbedtls-3.6.8.tar.bz2]" >&2
  exit 2
}
[[ $# -ge 3 && ( $1 == ps5 || $1 == host ) ]] || usage
target=$1
archive=$(realpath "$2")
work=$(realpath -m "$3")
shift 3
ftp_stou=0
tls_archive=
while [[ $# -gt 0 ]]; do
  case $1 in
    --ftp-stou) ftp_stou=1; shift ;;
    --tls) [[ $# -ge 2 ]] || usage; tls_archive=$(realpath "$2"); shift 2 ;;
    *) usage ;;
  esac
done
expected=8dadd7d2536a314f982ad05a651b713f426bf7d02cc2c76cffb9796f2218e6c5
actual=$(sha256sum "$archive")
if [[ ${actual%% *} != "$expected" ]]; then
  echo "curl 8.23.0 archive checksum mismatch" >&2
  exit 1
fi
if [[ -n $tls_archive ]]; then
  tls_expected=bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b
  tls_actual=$(sha256sum "$tls_archive")
  if [[ ${tls_actual%% *} != "$tls_expected" ]]; then
    echo "mbedTLS 3.6.8 archive checksum mismatch" >&2
    exit 1
  fi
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
if [[ $ftp_stou == 1 ]]; then
  patch_file="$(dirname -- "${BASH_SOURCE[0]}")/curl-8.23.0-ftp-stou.patch"
  patch --batch --fuzz=0 -d "$work/curl-8.23.0" -p1 < "$patch_file"
fi
ssl_flags=(-DCURL_ENABLE_SSL=OFF -DCURL_USE_OPENSSL=OFF -DCURL_USE_MBEDTLS=OFF)
if [[ -n $tls_archive ]]; then
  # mbedTLS 3.6 (Apache-2.0), default configuration with thread safety, static
  # libraries only. BFpilot runs each request on its own thread, so two HTTPS
  # look-ups can overlap; without these locks the shared PSA key slots and
  # random generator get corrupted (seen as a crash in the PC stress test).
  tar -xjf "$tls_archive" -C "$work"
  for option in MBEDTLS_THREADING_C MBEDTLS_THREADING_PTHREAD; do
    python3 "$work/mbedtls-3.6.8/scripts/config.py" -f "$work/mbedtls-3.6.8/include/mbedtls/mbedtls_config.h" set "$option"
  done
  cmake -S "$work/mbedtls-3.6.8" -B "$work/mbedtls-build" "${target_flags[@]}" \
    -DCMAKE_INSTALL_PREFIX="$work/install" -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF -DUSE_SHARED_MBEDTLS_LIBRARY=OFF \
    -DUSE_STATIC_MBEDTLS_LIBRARY=ON -DMBEDTLS_FATAL_WARNINGS=OFF
  cmake --build "$work/mbedtls-build" --parallel 4
  cmake --install "$work/mbedtls-build"
  cp "$work/mbedtls-3.6.8/LICENSE" "$work/install/LICENSE.mbedtls"
  ssl_flags=(-DCURL_ENABLE_SSL=ON -DCURL_USE_OPENSSL=OFF -DCURL_USE_MBEDTLS=ON
    -DMBEDTLS_INCLUDE_DIR="$work/install/include"
    -DMBEDTLS_LIBRARY="$work/install/lib/libmbedtls.a"
    -DMBEDX509_LIBRARY="$work/install/lib/libmbedx509.a"
    -DMBEDCRYPTO_LIBRARY="$work/install/lib/libmbedcrypto.a"
    -DCURL_CA_BUNDLE=none -DCURL_CA_PATH=none -DCURL_DISABLE_HSTS=ON -DCURL_DISABLE_ALTSVC=ON)
fi
cmake -S "$work/curl-8.23.0" -B "$work/build" "${target_flags[@]}" \
  -DCMAKE_INSTALL_PREFIX="$work/install" -DCMAKE_BUILD_TYPE=MinSizeRel \
  -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF \
  -DCURL_USE_LIBPSL=OFF -DCURL_USE_LIBSSH2=OFF -DCURL_USE_LIBSSH=OFF -DCURL_USE_GSSAPI=OFF \
  -DCURL_ZLIB=OFF -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DUSE_NGHTTP2=OFF -DUSE_LIBIDN2=OFF \
  -DCURL_DISABLE_LDAP=ON -DCURL_DISABLE_LDAPS=ON -DCURL_DISABLE_DICT=ON -DCURL_DISABLE_TELNET=ON \
  -DCURL_DISABLE_TFTP=ON -DCURL_DISABLE_POP3=ON -DCURL_DISABLE_IMAP=ON -DCURL_DISABLE_SMTP=ON \
  -DCURL_DISABLE_GOPHER=ON -DCURL_DISABLE_MQTT=ON -DCURL_DISABLE_RTSP=ON -DCURL_DISABLE_FILE=ON \
  -DCURL_DISABLE_SMB=ON -DCURL_DISABLE_WEBSOCKETS=ON -DCURL_DISABLE_PROXY=ON "${ssl_flags[@]}" \
  -DENABLE_THREADED_RESOLVER=OFF \
  -DBUILD_LIBCURL_DOCS=OFF -DBUILD_MISC_DOCS=OFF -DBUILD_EXAMPLES=OFF -DENABLE_CURL_MANUAL=OFF
cmake --build "$work/build" --parallel 4
cmake --install "$work/build"
cp "$work/curl-8.23.0/COPYING" "$work/install/COPYING.curl"
sha256sum "$work/install/lib/"*.a
