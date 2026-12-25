"""Run the Linux helper on archives whose name does not say what they hold.

Usage: python3 scripts/test_archive_names.py ENGINE
Builds a small ZIP with the standard library and saves it as .rar, as .cbr
and behind a program stub as .exe. Each copy must extract with all files.
"""
import argparse
import io
from pathlib import Path
import subprocess
import tempfile
import zipfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("engine", type=Path)
args = parser.parse_args()

content = {"page.txt": b"A page\n" * 200, "Chapter/one.bin": bytes(range(256)) * 64,
           "Chapter/empty.txt": b""}
data = io.BytesIO()
with zipfile.ZipFile(data, "w", zipfile.ZIP_DEFLATED) as archive:
    for name, body in content.items():
        archive.writestr(name, body)
stub = b"MZ" + bytes(4094)  # a program part as in a self-extracting file

with tempfile.TemporaryDirectory() as temp:
    temp = Path(temp)
    for name, prefix in (("book.rar", b""), ("comic.cbr", b""), ("setup.exe", stub)):
        src = temp / name
        src.write_bytes(prefix + data.getvalue())
        out = temp / (name + ".out")
        out.mkdir()
        result = subprocess.run([args.engine, src, out], capture_output=True, timeout=60)
        assert result.returncode == 0, (name, result.stdout)
        got = {str(p.relative_to(out)): p.read_bytes() for p in out.rglob("*") if p.is_file()}
        assert got == content, (name, sorted(got))
        print("ok", name)
