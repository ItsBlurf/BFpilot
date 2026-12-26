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

def dos_entry(kind, lba, length):
    entry = bytearray(16)
    struct.pack_into('<B3xII', entry, 4, kind, lba, length)
    return entry

def dos_sector(sector_size, *entries):
    boot = bytearray(sector_size)
    boot[510:512] = b'\x55\xaa'
    for index, entry in enumerate(entries):
        boot[446 + 16 * index:462 + 16 * index] = entry
    return boot

def extended_image(name, sector_size=512, kind=0x0f, fault=None):
    raw = root / f'raw-{sector_size}.img'
    sectors = raw.stat().st_size // sector_size
    base, first_relative = 2048, 16
    second_relative = first_relative + sectors + 32
    length = second_relative + 8 + sectors
    first_kind = 0x0c if fault == 'mixed' else 0x07
    first_link = dos_entry(kind, first_relative, sectors + 8)
    next_link = dos_entry(kind, second_relative, sectors + 8)
    last_link = bytearray(16)
    extra = bytearray(16)
    if fault == 'cycle':
        last_link = first_link
    if fault == 'inside-data':
        next_link = dos_entry(kind, first_relative + 9, sectors)
    if fault == 'outside':
        next_link = dos_entry(kind, length, 1)
    if fault == 'extra':
        extra = dos_entry(0x07, 32, 1)
    data_length = sectors + length if fault == 'oversized' else sectors
    with (root / name).open('wb') as image:
        image.truncate((base + length + 32) * sector_size)
        image.write(dos_sector(sector_size, dos_entry(kind, base, length)))
        image.seek(base * sector_size)
        image.write(dos_sector(sector_size, first_link))
        image.seek((base + first_relative) * sector_size)
        image.write(dos_sector(sector_size, dos_entry(first_kind, 8, data_length), next_link, extra))
        image.seek((base + second_relative) * sector_size)
        image.write(dos_sector(sector_size, dos_entry(0x07, 8, sectors), last_link))
        if fault not in (None, 'mixed'):
            return
        for relative in (first_relative + 8, second_relative + 8):
            image.seek((base + relative) * sector_size)
            with raw.open('rb') as volume:
                shutil.copyfileobj(volume, image)

extended_image('ebr.img')
extended_image('ebr-4kn.img', sector_size=4096, kind=0x85)
extended_image('ebr-mixed.img', kind=0x05, fault='mixed')
for fault in ('cycle', 'inside-data', 'outside', 'extra', 'oversized'):
    extended_image(f'ebr-{fault}.img', fault=fault)
PY

sha=third_party/unrar-ps5/lzma2601/C/Sha256.c
cc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie \
    -ffunction-sections -fdata-sections -Isrc scripts/test_ntfs_image.c src/ntfs_image.c \
    src/fs_at.c src/ntfs_partitions.c "$sha" "$archive" -Wl,--gc-sections -o "$fixture/test"
(
    cd -- "$fixture"
    sha256sum raw-512.img raw-4096.img mbr.img gpt.img dirty.img ebr*.img > before.sha256
)
"$fixture/test" "$fixture"/{raw-512,mbr,gpt,dirty,raw-4096,gpt-bad-header,gpt-bad-table,gpt-out-of-bounds,gpt-overlap,link,pipe,truncate,replace,replacement,unlink}.img \
    "$fixture"/{ebr,ebr-4kn,ebr-mixed,ebr-cycle,ebr-inside-data,ebr-outside,ebr-extra,ebr-oversized}.img
(
    cd -- "$fixture"
    sha256sum -c before.sha256
)

# Exercise the HTTP request parser and dispatcher over Unix socket pairs.
# Non-NTFS platform services are linked to an aborting stub.
flags=(-D_GNU_SOURCE '-Dsin_len=sin_zero[0]' -DBFPILOT_ENABLE_NTFS_IMAGE=1
    "-DBFPILOT_PKG_SOURCE_DIRECTORY=\"$fixture/pkg-sources\""
    -O1 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections
    -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc)
cc "${flags[@]}" -c scripts/test_ntfs_routes.c -o "$fixture/http.o"
aliases=()
while read -r symbol; do
    case "$symbol" in
        asset_request|bfpilot_appinst_firmware_major|bfpilot_diag_*|bfpilot_log|bfpilot_pkg_is_busy|bfpilot_tile_bootstrap_busy|bfpilot_autoload_busy|bfpilot_payload_download_busy|transfer_*)
            aliases+=("-Wl,--defsym=$symbol=unused_stub")
            ;;
    esac
done < <(nm -u "$fixture/http.o" | awk '{print $2}')
cc "${flags[@]}" -no-pie "$fixture/http.o" src/ntfs_routes.c src/ntfs_mount.c src/ntfs_partitions.c src/ntfs_image.c \
    third_party/miniz/{miniz,miniz_tdef,miniz_tinfl}.c \
    src/url_codec.c src/path_ops.c src/mime.c src/fs_at.c src/pkg_file.c src/pkg_source_codec.c src/pkg_source_journal.c \
    "$sha" "$archive" -Wl,--gc-sections "${aliases[@]}" \
    -pthread -o "$fixture/http"
cp --reflink=auto "$fixture/raw-512.img" "$fixture/http.img"
cp --reflink=auto "$fixture/raw-512.img" "$fixture/http-replacement.img"
ntfs_generation() {
    BFPILOT_NTFS_IMAGE_PATH="$1" "$fixture/http" generation |
        python3 -c 'import json, sys; print(json.load(sys.stdin)["entries"][0]["name"])'
}
first_generation=$(ntfs_generation "$fixture/http.img")
test "$(ntfs_generation "$fixture/http.img")" = "$first_generation"
mv -- "$fixture/http.img" "$fixture/http-original.img"
cp --reflink=auto "$fixture/http-replacement.img" "$fixture/http.img"
cmp "$fixture/http.img" "$fixture/http-original.img"
test "$(ntfs_generation "$fixture/http.img")" != "$first_generation"
echo "PASS independent processes share the unchanged image generation and reject byte-identical replacement identity"
capacity() {
    ntfsinfo -m "$1" | awk -F ': +' '
        /Cluster Size:/ { size = $2 }
        /Volume Size in Clusters:/ { total = $2 }
        /Free Clusters:/ { free = $2 }
        END { if (!size || !total || !free) exit 1; printf "%.0f %.0f\n", size * total, size * free }'
}
read -r total initial_free < <(capacity "$fixture/http.img")
ntfscp "$fixture/http-replacement.img" "$fixture/large.bin" '/Additional.bin'
read -r replacement_total replacement_free < <(capacity "$fixture/http-replacement.img")
test "$replacement_total" -eq "$total"
test "$replacement_free" -lt "$initial_free"
env -u BFPILOT_NTFS_IMAGE_PATH "$fixture/http" 404
BFPILOT_NTFS_IMAGE_PATH="$fixture/http.img" BFPILOT_NTFS_IMAGE_SECTOR=bad "$fixture/http" 503
BFPILOT_NTFS_IMAGE_PATH="$fixture/http.img" "$fixture/http" "$fixture/http.img" "$fixture/http-replacement.img" \
    "$total" "$initial_free" "$replacement_free"
cp --reflink=auto "$fixture/ebr.img" "$fixture/http-ebr.img"
cp --reflink=auto "$fixture/ebr.img" "$fixture/http-ebr-replacement.img"
BFPILOT_NTFS_IMAGE_PATH="$fixture/http-ebr.img" BFPILOT_NTFS_IMAGE_PARTITION=6 \
    "$fixture/http" "$fixture/http-ebr.img" "$fixture/http-ebr-replacement.img" "$total" "$initial_free" "$initial_free"
cp --reflink=auto "$fixture/raw-512.img" "$fixture/http-writable.img"
env -u BFPILOT_NTFS_IMAGE_WRITABLE BFPILOT_NTFS_IMAGE_PATH="$fixture/http-writable.img" \
    "$fixture/http" mkdir "$fixture/http-writable.img"
ntfsfix -n "$fixture/http-writable.img"
ntfscat "$fixture/http-writable.img" '/Résumé.txt' | cmp - "$fixture/small.bin"

# Editor requests through the real transfer.c handlers on a writable image.
text_objects=()
for source in scripts/test_ntfs_text.c src/ntfs_routes.c src/ntfs_mount.c src/ntfs_partitions.c \
        src/ntfs_image.c src/url_codec.c src/path_ops.c src/mime.c src/fs_at.c src/pkg_file.c \
        src/pkg_source_codec.c src/pkg_source_journal.c src/text_format.c src/staging.c src/tree_walk.c "$sha"; do
    object="$fixture/text-$(basename "$source" .c).o"
    cc "${flags[@]}" -DBFPILOT_NTFS_TEST_HOOKS -Wno-error -Wno-unused-function -Wno-unused-parameter -c "$source" -o "$object"
    text_objects+=("$object")
done
# Stub only what a trial link reports missing (platform services the editor
# path never reaches); libc and the image backend stay real.
text_aliases=()
while read -r symbol; do
    text_aliases+=("-Wl,--defsym=$symbol=unused_stub")
done < <(cc "${flags[@]}" -no-pie "${text_objects[@]}" "$archive" -Wl,--gc-sections -rdynamic -pthread -lm \
             -o "$fixture/text-trial" 2>&1 | sed -n "s/.*undefined reference to [\`']\([^']*\)'.*/\1/p" | sort -u)
cc "${flags[@]}" -no-pie "${text_objects[@]}" "$archive" -Wl,--gc-sections "${text_aliases[@]}" \
    -rdynamic -pthread -lm -o "$fixture/text"
cp --reflink=auto "$fixture/raw-512.img" "$fixture/text.img"
BFPILOT_NTFS_IMAGE_WRITABLE=1 BFPILOT_NTFS_IMAGE_PATH="$fixture/text.img" "$fixture/text"
mkdir "$fixture/select"
"$fixture/text" select "$fixture/raw-512.img" "$fixture/ebr.img" "$fixture/select"
ntfsfix -n "$fixture/text.img"
test "$(ntfscat "$fixture/text.img" '/Notes-収.txt')" = "final text"
test "$(ntfscat "$fixture/text.img" '/Tree-ü/a.txt')" = "beta beta"
test "$(ntfscat "$fixture/text.img" '/Tree-ü/sub/big.bin' | wc -c)" = 307207
test "$(ntfscat "$fixture/text.img" '/single.txt')" = "one"
ntfsls -p /Linked "$fixture/text.img" | grep -qx first.txt
ntfsls -p / "$fixture/text.img" | grep -q '^\.bfpilot-upload' && { echo "staged leftovers in text.img"; exit 1; }
echo "PASS NTFS-3G reads the editor and imported files and sees no leftovers"

cc "${flags[@]}" -no-pie scripts/test_ntfs_writer.c src/ntfs_image.c src/ntfs_partitions.c \
    src/fs_at.c "$sha" "$archive" -Wl,--gc-sections -o "$fixture/writer"
for kind in writable hibernated failed-flush guarded files; do
    cp --reflink=auto "$fixture/raw-512.img" "$fixture/$kind.img"
done
python3 -c 'import sys; sys.stdout.buffer.write(b"HIBR" + bytes(4092))' > "$fixture/hiber"
ntfscp "$fixture/hibernated.img" "$fixture/hiber" '/HiBeRfIl.SyS'
sha256sum "$fixture/dirty.img" "$fixture/hibernated.img" > "$fixture/write-refusal.sha"
cp --reflink=auto "$fixture/ebr.img" "$fixture/guarded-ebr.img"
"$fixture/writer" "$fixture"/{writable,dirty,hibernated,failed-flush,guarded,guarded-ebr,files}.img
sha256sum -c "$fixture/write-refusal.sha"
ntfsfix -n "$fixture/writable.img"
ntfscat "$fixture/writable.img" '/Résumé.txt' | cmp - "$fixture/small.bin"
ntfsls -p '/Équipe' "$fixture/writable.img" | grep -Fx '資料'
ntfsfix -n "$fixture/files.img"
python3 -c 'import sys; sys.stdout.buffer.write(bytes((i * 7 + i // 4093) % 251 for i in range(1234567)))' > "$fixture/kept.expected"
ntfscat "$fixture/files.img" /kept.bin | cmp - "$fixture/kept.expected"
test "$(ntfsls -p / "$fixture/files.img" | grep -vxF -e '.' -e '..' | LC_ALL=C sort | tr '\n' ' ')" = "Music-🎵.bin Résumé.txt kept.bin "
echo "PASS NTFS-3G reads the file written by the Slate writer and sees no leftovers"
