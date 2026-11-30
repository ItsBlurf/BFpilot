#!/usr/bin/env bash
set -euo pipefail

if (( $# != 1 )); then
    echo "Usage: bash scripts/test_ntfs_image.sh /path/to/libbfpilot_slate_ro.a" >&2
    exit 2
fi
archive=$(realpath -- "$1")
cd -- "$(dirname -- "$0")/.."
fixture=$(mktemp -d -p /var/tmp bfpilot-slate-image.XXXXXXXX)
trap 'rm -rf -- "$fixture"' EXIT

printf 'abc fixture xyz' > "$fixture/small.bin"
python3 - "$fixture/large.bin" <<'PY'
import sys
from pathlib import Path
Path(sys.argv[1]).write_bytes(bytes(range(256)) * 4096)
PY
for sector in 512 4096; do
    volume="$fixture/raw-$sector.img"
    truncate -s 64M "$volume"
    mkntfs -Q -F -s "$sector" -c 4096 -L BFPILOT_RO "$volume" > "$fixture/mkntfs.log" 2>&1
    ntfscp "$volume" "$fixture/small.bin" '/Résumé.txt'
    ntfscp "$volume" "$fixture/large.bin" '/Music-🎵.bin'
done
for name in dirty truncate replace replacement unlink; do
    cp --reflink=auto "$fixture/raw-512.img" "$fixture/$name.img"
done
ntfsfix "$fixture/dirty.img" > "$fixture/dirty.log" 2>&1
ln -s "$fixture/raw-512.img" "$fixture/link.img"
mkfifo "$fixture/pipe.img"

python3 - "$fixture" <<'PY'
from pathlib import Path
import shutil
import struct
import sys
from uuid import UUID
from zlib import crc32

root = Path(sys.argv[1])
raw = root / 'raw-512.img'
first = 2048
count = raw.stat().st_size // 512
last = first + count - 1
capacity = last + 66
legacy = bytearray(512)
legacy[510:] = b'\x55\xaa'
legacy[450] = 7
struct.pack_into('<II', legacy, 454, first, count)
protective = bytearray(legacy)
protective[450] = 0xee
struct.pack_into('<II', protective, 454, 1, capacity - 1)

def disk(name, mbr, after=b''):
    with (root / name).open('wb') as image:
        image.truncate(capacity * 512)
        image.write(mbr)
        image.write(after)
        image.seek(512 * first)
        with raw.open('rb') as ntfs:
            shutil.copyfileobj(ntfs, image)

def record(table, index, begin, end):
    offset = index * 128
    table[offset:offset + 16] = UUID('ebd0a0a2-b9e5-4433-87c0-68b6b72699c7').bytes_le
    table[offset + 16:offset + 32] = UUID(int=index + 1).bytes_le
    struct.pack_into('<QQ', table, offset + 32, begin, end)

def gpt_header(table):
    data = bytearray(512)
    data[:8] = b'EFI PART'
    struct.pack_into('<IIIIQQQQ', data, 8, 0x10000, 92, 0, 0, 1, capacity - 1,
                     34, capacity - 34)
    data[56:72] = UUID('12345678-1111-2222-3333-aaaaaaaaaaaa').bytes_le
    struct.pack_into('<QIII', data, 72, 2, 128, 128, crc32(table))
    struct.pack_into('<I', data, 16, crc32(data[:92]))
    return data

disk('mbr.img', legacy)
table = bytearray(128 * 128)
record(table, 0, first, last)
header = gpt_header(table)
disk('gpt.img', protective, header + table)
header[16] ^= 1
disk('gpt-bad-header.img', protective, header + table)
header = gpt_header(table)
table[200] ^= 1
disk('gpt-bad-table.img', protective, header + table)
table[200] ^= 1
record(table, 1, last + 1, capacity + 1)
disk('gpt-out-of-bounds.img', protective, gpt_header(table) + table)
record(table, 1, first, first + 20)
disk('gpt-overlap.img', protective, gpt_header(table) + table)
PY

cc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie \
    -Isrc scripts/test_ntfs_image.c src/ntfs_image.c src/ntfs_partitions.c "$archive" -o "$fixture/test"
(
    cd -- "$fixture"
    sha256sum raw-512.img raw-4096.img mbr.img gpt.img dirty.img > before.sha256
)
"$fixture/test" "$fixture"/{raw-512,mbr,gpt,dirty,raw-4096,gpt-bad-header,gpt-bad-table,gpt-out-of-bounds,gpt-overlap,link,pipe,truncate,replace,replacement,unlink}.img
(
    cd -- "$fixture"
    sha256sum -c before.sha256
)

# Exercise the HTTP request parser and dispatcher over Unix socket pairs.
# Non-NTFS platform services are linked to an aborting stub.
flags=(-D_GNU_SOURCE '-Dsin_len=sin_zero[0]' -DBFPILOT_ENABLE_NTFS_IMAGE=1
    -O1 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections
    -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc)
cc "${flags[@]}" -c scripts/test_ntfs_routes.c -o "$fixture/http.o"
aliases=()
while read -r symbol; do
    case "$symbol" in
        asset_request|bfpilot_appinst_firmware_major|bfpilot_diag_*|bfpilot_log|bfpilot_pkg_is_busy|bfpilot_tile_bootstrap_busy|transfer_*)
            aliases+=("-Wl,--defsym=$symbol=unused_stub")
            ;;
    esac
done < <(nm -u "$fixture/http.o" | awk '{print $2}')
cc "${flags[@]}" -no-pie "$fixture/http.o" src/ntfs_routes.c src/ntfs_partitions.c src/ntfs_image.c \
    src/url_codec.c src/path_ops.c src/mime.c "$archive" -Wl,--gc-sections "${aliases[@]}" \
    -pthread -o "$fixture/http"
cp --reflink=auto "$fixture/raw-512.img" "$fixture/http.img"
cp --reflink=auto "$fixture/raw-512.img" "$fixture/http-replacement.img"
env -u BFPILOT_NTFS_IMAGE_PATH "$fixture/http" 404
BFPILOT_NTFS_IMAGE_PATH="$fixture/http.img" BFPILOT_NTFS_IMAGE_SECTOR=bad "$fixture/http" 503
BFPILOT_NTFS_IMAGE_PATH="$fixture/http.img" "$fixture/http" "$fixture/http.img" "$fixture/http-replacement.img"
