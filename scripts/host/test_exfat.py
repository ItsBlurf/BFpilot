#!/usr/bin/env python3
"""Test real exFAT images with BFpilot's Linux host on private loopback.
Requires root, mkfs.exfat, mount.exfat-fuse, fsck.exfat and loop devices.
Usage: test_exfat.py /path/to/bfpilot-host
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import urllib.parse
import urllib.request

if len(sys.argv) == 2:
    os.execvp("unshare", ["unshare", "--mount", "--propagation", "private", "--net",
                          "--pid", "--fork", "--mount-proc", "--kill-child",
                          sys.executable, "-B", __file__, sys.argv[1], "--isolated"])
if sys.argv[2:] != ["--isolated"] or os.getpid() != 1:
    raise SystemExit("Usage: test_exfat.py /path/to/bfpilot-host")
subprocess.run(["ip", "link", "set", "lo", "up"], check=True)

BIN = Path(sys.argv[1]).resolve()
HOST = Path(__file__).resolve().parent


def run(*cmd):
    return subprocess.check_output(cmd, text=True).strip()


def get(path, **fields):
    body = urllib.parse.urlencode(fields).encode() if fields else None
    with urllib.request.urlopen("http://127.0.0.1:5905" + path, body, timeout=10) as r:
        return json.load(r)


def hashes(root):
    return {f.relative_to(root): hashlib.sha256(f.read_bytes()).digest()
            for f in root.rglob("*") if f.is_file()}


def copy(source, target, usb_files=0):
    get("/api/fs/copy", src=source, dst=target, overwrite=0)
    live = []
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        status = get("/api/fs/job/status")
        if not status["busy"]:
            assert not status["error"], status
            if usb_files:
                if usb_files > 32:
                    assert any(s["copiedBytes"] and s["doneFiles"] for s in live), "missing progress"
                assert not any(s["totalKnown"] and s["doneFiles"] < usb_files for s in live), "unexpected second walk"
            return status
        live.append(status)
        time.sleep(.002)
    raise TimeoutError(source)


def exercise(root, cluster):
    fix = root / "fixture"
    for name in ("data", "mnt/usb1", "mnt/usb6", "system_data", "user", "fake"):
        (fix / name).mkdir(parents=True)
    # A link and a plain empty slot must not appear as other mounted drives.
    usb = fix / "mnt/usb6"
    (fix / "mnt/usb2").symlink_to("usb6")
    image = root / "volume.img"
    with image.open("xb") as f:
        f.truncate(max(192 << 20, cluster * 64))
    run("mkfs.exfat", "-q", "-c", str(cluster), image)
    device = run("losetup", "--find", "--show", image)
    try:
        run("mount.exfat-fuse", device, usb)
        try:
            tree = usb / "Games"
            sub = tree / "Música"
            sub.mkdir(parents=True)
            (sub / "empty").mkdir()
            (tree / "large.bin").write_bytes(os.urandom((4 << 20) + 213))
            # A tiny file still consumes a whole cluster. Bound physical space.
            for i in range(max(2, min(64, (64 << 20) // cluster))):
                (sub / f"file-{i}.bin").write_bytes(bytes([i]) * (i * 123))
            expected = hashes(tree)
            vfs = os.statvfs(usb)
            assert vfs.f_frsize == cluster
            log = root / "server.log"
            server = subprocess.Popen(["bash", HOST / "run_host.sh", BIN, fix, log],
                                      env=dict(os.environ, BFPILOT_FAKE_DIR=str(fix / "fake")))
            try:
                for _ in range(80):
                    if server.poll() is not None:
                        raise RuntimeError(log.read_text()[-1200:])
                    try:
                        get("/api/status")
                        break
                    except OSError:
                        time.sleep(.1)
                else:
                    raise TimeoutError("host not ready")
                places = get("/api/fs/places")
                drives = [x for x in places["places"] if x["kind"] in ("usb", "ext")]
                assert drives == places["mounts"] and len(drives) == 1, drives
                drive = drives[0]
                assert drive["path"] == "/mnt/usb6" and drive["mounted"], drive
                assert drive["totalBytes"] == cluster * vfs.f_blocks, drive
                assert drive["availableBytes"] == cluster * vfs.f_bavail, drive
                stats = copy("/mnt/usb6/Games", "/data/copy", usb_files=len(expected))
                assert stats["doneFiles"] == len(expected)
                assert hashes(fix / "data/copy/Games") == expected
                copy("/data/copy/Games", "/mnt/usb6/back")
                assert hashes(usb / "back/Games") == expected == hashes(tree)
                assert (usb / "back/Games/Música/empty").is_dir()
            finally:
                server.terminate()
                server.wait(timeout=10)
            assert "ERROR: AddressSanitizer" not in log.read_text() and "runtime error:" not in log.read_text()
        finally:
            run("umount", usb)
            time.sleep(.3)
        run("fsck.exfat", "-n", device)
    finally:
        run("losetup", "-d", device)
    print(f"PASS exFAT {cluster} B clusters, detection, space, copy both ways, progress, fsck", flush=True)


for size in (1 << power for power in range(9, 26)):  # 512 B to 32 MiB
    with tempfile.TemporaryDirectory(prefix="bf-exfat-") as folder:
        exercise(Path(folder), size)
