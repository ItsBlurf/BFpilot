"""Run the Linux helper against a one-file RAR5 volume set from every part.

Usage: python3 scripts/test_rar_parts.py ENGINE SHA256 PART1 PART2 [PART3 ...]
Pass the SHA-256 of the uncompressed file, parts in order and an optional
test password in BF_TEST_RAR_PASSWORD. Use small synthetic fixtures.
"""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("engine", type=Path)
parser.add_argument("digest")
parser.add_argument("parts", type=Path, nargs="+")
args = parser.parse_args()
password = os.environ.get("BF_TEST_RAR_PASSWORD", "")
if not 2 <= len(args.parts) <= 32:
    parser.error("Supply 2 to 32 ordered test volumes")


def extract(src, out, success):
    out.mkdir()
    result = subprocess.run([args.engine, src, out, password, "2"],
                            capture_output=True, timeout=60)
    if not success:
        assert result.returncode == 5, (src, result.stdout)
        return
    assert result.returncode == 0, (src, result.stdout)
    files = [name for name in out.rglob("*") if name.is_file()]
    assert len(files) == 1, files
    with files[0].open("rb") as data:
        assert hashlib.file_digest(data, "sha256").hexdigest() == args.digest


for pattern, start in [("book.part{}.rar", 1), ("disk.PART{:03}.RAR", 1),
                       ("disk_{}.rar", 0), ("disk.rar.{:03}", 1)]:
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        volumes = []
        for index, part in enumerate(args.parts, start):
            path = folder / pattern.format(index)
            path.write_bytes(part.read_bytes())
            volumes.append(path)
        for i, part in enumerate(volumes):
            extract(part, folder / str(i), True)
        volumes[0].unlink()
        extract(volumes[-1], folder / "missing", False)
    print(pattern, "all volumes and missing first checked")
