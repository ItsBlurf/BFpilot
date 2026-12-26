#!/usr/bin/env bash
# Structural and dependency checks for the one-ELF BFpilot release.
set -euo pipefail

find_tool() {
  local name="$1"
  if [[ -n "${LLVM_BINDIR:-}" ]]; then
    [[ -x "${LLVM_BINDIR}/${name}" ]] && { printf '%s\n' "${LLVM_BINDIR}/${name}"; return; }
    [[ -x "${LLVM_BINDIR}/${name}.exe" ]] && { printf '%s\n' "${LLVM_BINDIR}/${name}.exe"; return; }
  fi
  command -v "${name}" 2>/dev/null || command -v "${name}.exe" 2>/dev/null || true
}

READELF="$(find_tool llvm-readelf)"
[[ -n "${READELF}" ]] || READELF="$(find_tool readelf)"
READOBJ="$(find_tool llvm-readobj)"
STRINGS="$(find_tool llvm-strings)"
[[ -n "${STRINGS}" ]] || STRINGS="$(find_tool strings)"

[[ -n "${READELF}" ]] || { echo "inspect-imports: readelf is required" >&2; exit 1; }
[[ -n "${STRINGS}" ]] || { echo "inspect-imports: strings is required" >&2; exit 1; }

file="${1:-bfpilot.elf}"
[[ $# -le 1 ]] || { echo "inspect-imports: expected one release ELF" >&2; exit 1; }
[[ -f "${file}" ]] || { echo "inspect-imports: missing ${file}" >&2; exit 1; }

for obsolete in \
  bfpilot-launcher-installer.elf \
  bfpilot-pkg-installer.elf \
  bfpilot-archive-worker.elf \
  build/internal/bfpilot-appinst-helper.elf; do
  if [[ -f "${obsolete}" ]]; then
    echo "inspect-imports: obsolete helper artifact still exists: ${obsolete}" >&2
    exit 1
  fi
done

header="$("${READELF}" -h "${file}")"
for expected in \
  'Class:.*ELF64' \
  'Data:.*little endian' \
  'OS/ABI:.*(FreeBSD|System V|SYSV|NONE)' \
  'Type:.*DYN' \
  'Machine:.*(X86-64|x86-64)'; do
  printf '%s\n' "${header}" | grep -E "${expected}" >/dev/null || {
    echo "inspect-imports: invalid PS5 ELF header (${expected})" >&2
    exit 1
  }
done

needed_libraries() {
  if [[ -n "${READOBJ}" ]]; then
    "${READOBJ}" --needed-libs "$1" 2>/dev/null |
      grep -E '^[[:space:]]+[^[:space:]]+\.sprx$' | sed -E 's/^[[:space:]]+//'
  else
    "${READELF}" -d "$1" 2>/dev/null |
      sed -nE 's/.*Shared library: \[([^]]+)\].*/\1/p'
  fi
}

needed="$(needed_libraries "${file}" || true)"
for required in libSceIpmi.sprx libSceAppInstUtil.sprx; do
  printf '%s\n' "${needed}" | grep -Fx "${required}" >/dev/null || {
    echo "inspect-imports: one-ELF installer is missing ${required}" >&2
    printf '%s\n' "${needed}" >&2
    exit 1
  }
done
if printf '%s\n' "${needed}" |
   grep -E 'libSceSystemService\.sprx|libSceUserService\.sprx|libkernel_sys\.sprx|libSceFsInternalForVsh\.sprx' >/dev/null; then
  echo "inspect-imports: unnecessary privileged dependency found" >&2
  printf '%s\n' "${needed}" >&2
  exit 1
fi

# A payload does not start when the console's firmware lacks one function it
# needs. Only functions known from many firmwares may be needed; declare any
# other one weak, or load it on first use (see src/platform_ps5.c).
for elf in "${file}" build/internal/*.elf; do
  unknown="$("${READELF}" --dyn-syms -W "${elf}" | tr -d '\r' |
    awk '$5 == "GLOBAL" && $7 == "UND" && $8 != "" { print $8 }' |
    grep -vxFf <(tr -d '\r' < scripts/required_functions.txt) || true)"
  [[ -z "${unknown}" ]] || {
    echo "inspect-imports: ${elf} needs functions that are not in scripts/required_functions.txt:" >&2
    printf '%s\n' "${unknown}" >&2
    exit 1
  }
done

# The SDK's own copies of some file functions return the error number itself
# and leave errno alone, so a failure looks like success or like an open file.
# Use the bfpilot_fs_* functions in src/fs_at.c for those. umask cannot fail,
# and posix_fallocate and posix_fadvise return the error number by definition.
"${PYTHON:-python3}" - "${file}" build/internal/*.elf <<'PY'
import re, struct, sys
allowed = {60: 'umask', 530: 'posix_fallocate', 531: 'posix_fadvise'}
stub = re.compile(rb'\x48\xc7\xc0(....)\x49\x89\xca\x0f\x05\xc3', re.S)
def called(data):
    # The linker keeps some copies that nothing calls. Look for real calls.
    table, count = struct.unpack_from('<Q', data, 32)[0], struct.unpack_from('<H', data, 56)[0]
    for i in range(count):
        kind, flags, start, _, _, size = struct.unpack_from('<IIQQQQ', data, table + 56 * i)
        if kind != 1 or not flags & 1: continue
        code = data[start:start + size]
        copies = {m.start(): int.from_bytes(m[1], 'little') for m in stub.finditer(code)}
        for m in re.finditer(rb'(?=[\xe8\xe9](....))', code, re.S):
            target = m.start() + 5 + struct.unpack('<i', m[1])[0]
            if target in copies: yield copies[target]
        # An address kept in a register: lea reg, [rip + offset]
        for m in re.finditer(rb'(?=[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d](....))', code, re.S):
            target = m.start() + 7 + struct.unpack('<i', m[1])[0]
            if target in copies: yield copies[target]
for name in sys.argv[1:]:
    numbers = set(called(open(name, 'rb').read()))
    if 60 not in numbers and name == sys.argv[1]:
        sys.exit('inspect-imports: umask is always called, so this check no longer finds the SDK copies')
    if numbers - allowed.keys():
        sys.exit(f'inspect-imports: {name} uses SDK functions that hide errors, system calls {sorted(numbers - allowed.keys())}')
PY

if grep -nE '\b__syscall\(' src/*.c src/*.h src/*.inc src/*.cpp src/*.hpp; then
  echo "inspect-imports: __syscall hides errors too, use bfpilot_syscall" >&2
  exit 1
fi

# The helpers are embedded packed: check each one before packing, and that the
# release really contains the packed bytes.
require_helper_string() {
  "${STRINGS}" "$1" 2>/dev/null | grep -aF "$2" >/dev/null || {
    echo "inspect-imports: missing marker in $1: $2" >&2
    exit 1
  }
}

require_string() {
  "${STRINGS}" "${file}" 2>/dev/null | grep -aF "$1" >/dev/null || {
    echo "inspect-imports: missing all-in-one marker: $1" >&2
    exit 1
  }
}

require_string 'sceAppInstUtilInitialize'
require_string 'sceAppInstUtilAppInstallAll'
require_string 'direct_tile+embedded_pkg_worker'
require_helper_string build/internal/bfpilot-pkg-worker.elf 'sceAppInstUtilInstallByPackage'
require_string '/api/fs/pkg/install'
require_string '/api/fs/archive/prepare'
require_string '/api/fs/download/prepare'

abi_source="src/appinst_pkg_abi.h"
grep -F '#include "appinst_pkg_abi.h"' src/pkg_worker_main.c >/dev/null || {
  echo "inspect-imports: PKG worker is missing its ABI header" >&2
  exit 1
}
for shape in \
  'languages[30][8]' \
  'playgo_scenario_ids[64][3]' \
  'content_ids[64][48]' \
  'unknown[6480]' \
  'sizeof(appinst_playgo_info_t) == 9984'; do
  grep -F "${shape}" "${abi_source}" >/dev/null || {
    echo "inspect-imports: AppInst ABI guard missing: ${shape}" >&2
    exit 1
  }
done

if grep -R -E 'appinst_dispatch|appinst_helper|internal_helper_blob' \
     Makefile src >/dev/null; then
  echo "inspect-imports: obsolete AppInst helper architecture remains" >&2
  exit 1
fi

echo "== ${file} =="
echo "file size: $(wc -c < "${file}" | tr -d '[:space:]') bytes"
echo "needed libraries:"
printf '%s\n' "${needed}"
grep -F 'PKG_WORKER_BIN := build/internal/' Makefile >/dev/null || {
  echo "inspect-imports: private embedded PKG worker is not wired" >&2
  exit 1
}
"${PYTHON:-python3}" - "${file}" build/internal/{bfpilot-pkg-worker,bf-pkg-source,bfpilot-full-archive}.lzma \
  ${BFPILOT_HTTPS:+build/internal/cacert.lzma} <<'PY'
import sys
release = open(sys.argv[1], 'rb').read()
for name in sys.argv[2:]:
    blob = open(name, 'rb').read()
    if not blob.startswith(b'BFLZ') or blob not in release:
        sys.exit(f'inspect-imports: {name} is not embedded')
PY
grep -F 'BFPILOT_EMBED(bfpilot_pkg_worker_elf' src/pkg_worker_client.c >/dev/null || {
  echo "inspect-imports: private PKG worker is not embedded" >&2
  exit 1
}

echo "inspect-imports: one distributed ELF with direct tile AppInst and embedded PKG worker passed"
