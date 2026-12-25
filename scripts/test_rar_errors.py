"""Check what the Linux helper reports for an incomplete RAR4 volume set.

Usage: python3 scripts/test_rar_errors.py ENGINE PART1 PART2 PART3 [...]
Pass a RAR4 volume set of one file in order (rar a -ma4 -v...). The set
without its last part, and with the end block cut from the part before,
must report a missing volume. Set BF_TEST_SMALL_DIR to an empty folder on
a file system smaller than the file (for example a 1 MiB tmpfs) to also
check that the whole set reports too little free space there.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("engine", type=Path)
parser.add_argument("parts", type=Path, nargs="+")
args = parser.parse_args()
if not 3 <= len(args.parts) <= 32:
    parser.error("Supply 3 to 32 ordered test volumes")
MISSING, NO_SPACE = 5, 8


def run(src, out):
    result = subprocess.run([args.engine, src, out], capture_output=True, timeout=120)
    return result.returncode, result.stdout


with tempfile.TemporaryDirectory() as temp:
    temp = Path(temp)
    kept = args.parts[:-1]
    for part in kept:
        shutil.copy(part, temp / part.name)
    last = temp / kept[-1].name
    data = last.read_bytes()
    # RAR4 end of archive block: type 0x7b, its size in bytes 5..6.
    for at in range(len(data) - 7, max(len(data) - 64, 0), -1):
        if data[at + 2] == 0x7B and int.from_bytes(data[at + 5:at + 7], "little") == len(data) - at:
            last.write_bytes(data[:at])
            break
    else:
        raise SystemExit("no RAR4 end block in " + str(kept[-1]))
    out = temp / "out"
    out.mkdir()
    code, text = run(temp / kept[0].name, out)
    assert code == MISSING, ("set without its last part", code, text)
    print("ok set without its last part and end block")

small = os.environ.get("BF_TEST_SMALL_DIR")
if small:
    code, text = run(args.parts[0], small)
    assert code == NO_SPACE, ("set larger than the free space", code, text)
    print("ok set larger than the free space")
