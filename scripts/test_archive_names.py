"""Run the Linux helper on archives whose name does not say what they hold.

Usage: python3 scripts/test_archive_names.py ENGINE
Builds a small ZIP with the standard library and saves it as .rar, as .cbr
and behind a program stub as .exe. Each copy must extract with all files.
Compressed TARs are tried under a new name, joined, cut and with a damaged part.
"""
import argparse
import gzip
import io
import lzma
from pathlib import Path
import subprocess
import tarfile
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
tar = io.BytesIO()
with tarfile.open(fileobj=tar, mode="w") as archive:
    for name, body in content.items():
        info = tarfile.TarInfo(name)
        info.size = len(body)
        archive.addfile(info, io.BytesIO(body))


def gz(first_name, body=tar.getvalue()):
    out = io.BytesIO()
    with gzip.GzipFile(first_name, "wb", fileobj=out, mtime=0) as packed:
        packed.write(body)
    return out.getvalue()


stub = b"MZ" + bytes(4094)  # a program part as in a self-extracting file

with tempfile.TemporaryDirectory() as temp:
    temp = Path(temp)
    member = tar.getvalue().index(b"Chapter/one.bin")
    half = tar.getvalue()[:tar.getvalue().index(b"Chapter/one.bin") + 2000]
    cases = [("book.rar", data.getvalue()), ("comic.cbr", data.getvalue()), ("setup.exe", stub + data.getvalue()),
             ("game (1).tar.gz", gz("game.tar")), ("new.tgz", gz("game.tar")), ("new.tpz", gz("game.tar")),
             ("plain.tar.gz", tar.getvalue()), ("zip.tgz", data.getvalue()),
             ("old.tar.lzma", lzma.compress(tar.getvalue(), format=lzma.FORMAT_ALONE)),
             ("cut.tar.gz", gz("cut.tar", half)),
             # The second part of a joined archive is damaged: never report that as complete.
             ("cut-parts.tar.gz", gz("a", tar.getvalue()[:member]) + b"\x1f\x8c" + gz("b", tar.getvalue()[member:])[2:]),
             ("cut-zeros.tar.gz", gz("a", tar.getvalue()[:member]) + bytes(4096)),
             ("parts.tar.gz", gz("a", tar.getvalue()[:member]) + gz("b", tar.getvalue()[member:]))]
    for name, body in cases:
        src = temp / name
        src.write_bytes(body)
        out = temp / (name + ".out")
        out.mkdir()
        result = subprocess.run([args.engine, src, out], capture_output=True, timeout=60)
        if name.startswith("cut"):
            assert result.returncode not in (0, None), name
            print("ok", name, "refused")
            continue
        assert result.returncode == 0, (name, result.stdout)
        got = {str(p.relative_to(out)): p.read_bytes() for p in out.rglob("*") if p.is_file()}
        assert got == content, (name, sorted(got))
        print("ok", name)
