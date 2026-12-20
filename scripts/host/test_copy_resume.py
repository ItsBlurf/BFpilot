"""Run against a disposable host fixture with a separate tmpfs on mnt/usb0."""
import hashlib
import json
from pathlib import Path
import sys
import time
import urllib.parse
import urllib.request

root = Path(sys.argv[1])
base = "http://127.0.0.1:5905"
source = root / "data/resume-source.bin"
dst = root / "mnt/usb0"
assert dst.stat().st_dev != source.parent.stat().st_dev
target = dst / source.name
src_path = "/data/" + source.name
dst_path = "/mnt/usb0"
stage = dst / ".bfpilot-staging"
key = hashlib.sha256((src_path + "\0" + dst_path + "/" + source.name).encode()).hexdigest()
part = stage / ("resume-" + key + ".part")


def transfer(action, resume, cancel=False):
    data = urllib.parse.urlencode(dict(src=src_path, dst=dst_path, overwrite=1, resume=resume)).encode()
    with urllib.request.urlopen(base + "/api/fs/" + action, data=data, timeout=10) as r:
        assert r.status == 200
    if cancel:
        deadline = time.monotonic() + 10
        while True:
            try:
                if part.stat().st_size > len(b"stale"):
                    break
            except FileNotFoundError:
                pass
            assert time.monotonic() < deadline, "No new partial copy was saved"
            time.sleep(.001)
        with urllib.request.urlopen(base + "/api/fs/job/cancel", timeout=10) as r:
            assert r.status == 200
    for _ in range(300):
        with urllib.request.urlopen(base + "/api/fs/job/status", timeout=10) as r:
            job = json.load(r)
        if not job["busy"]:
            return job["error"]
        time.sleep(.05)
    raise TimeoutError()


def checksum(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.digest()


with source.open("xb") as f:
    for i in range(65):
        f.write(bytes([i]) * (1 << 20))
want = checksum(source)
stage.mkdir(exist_ok=True)
target.write_bytes(b"keep")
with source.open("rb") as f:
    prefix = f.read((7 << 20) + 137)
part.write_bytes(prefix)
with part.open("r+b") as f:
    f.seek(300117)
    f.write(b"x")
assert transfer("move", 1) and target.read_bytes() == b"keep" and checksum(source) == want
assert part.is_file()
print("PASS mismatched prefix keeps old destination and source")
assert not transfer("copy", 0) and not part.exists() and checksum(target) == want
print("PASS explicit restart")
part.symlink_to(target)
assert transfer("move", 1) and part.is_symlink() and checksum(source) == want
part.unlink()
print("PASS link rejected")
part.write_bytes(prefix)
assert not transfer("copy", 1) and checksum(target) == want and not part.exists()
print("PASS verified copy from unaligned partial")
part.write_bytes(prefix)
assert not transfer("move", 1) and checksum(target) == want and not source.exists()
assert not part.exists()
target.unlink()
print("PASS resumed cross-drive move")
with source.open("xb") as f:
    f.truncate(300 << 20)
    f.seek(280 << 20)
    f.write(b"nonzero tail")
assert transfer("move", 1, cancel=True)
assert source.exists() and not target.exists() and 0 < part.stat().st_size <= source.stat().st_size
print("PASS cancelled pipeline move retained a private prefix and source")
assert not transfer("copy", 1) and checksum(target) == checksum(source) and not part.exists()
target.unlink()
print("PASS cancelled pipeline transfer resumed")
part.write_bytes(b"stale")
assert transfer("move", 0, cancel=True)
assert source.exists() and not target.exists() and part.stat().st_size > len(b"stale")
want = checksum(source)
assert not transfer("move", 1) and not source.exists() and checksum(target) == want
assert not part.exists()
target.unlink()
print("PASS interrupted restart keeps source and resumes verified move")
