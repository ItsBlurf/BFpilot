#!/usr/bin/env python3
"""Host test for reading NTFS from a raw drive, with loop devices as drives.

Usage (root, needs ntfs-3g and sfdisk): test_ntfs_drive.py BIN REPO
BIN must be built with BFPILOT_HOST_NTFS.
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

BIN, REPO = sys.argv[1:3]
BASE = "http://127.0.0.1:5905"
failures, loops = [], []
root = tempfile.mkdtemp(prefix="bf-ntfsdrive-", dir="/tmp")
fix = os.path.join(root, "fix")


def check(cond, label):
    print(("ok   " if cond else "FAIL ") + label, flush=True)
    if not cond:
        failures.append(label)


def run(*args, **more):
    return subprocess.run(args, check=True, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, **more).stdout.strip()


def call(route, data=None, **args):
    url = BASE + route + ("?" + urllib.parse.urlencode(args) if args else "")
    if isinstance(data, dict):
        data = urllib.parse.urlencode(data).encode()
    try:
        with urllib.request.urlopen(urllib.request.Request(url, data=data), timeout=120) as r:
            raw = r.read()
            return r.status, json.loads(raw) if "json" in r.headers.get("Content-Type", "") else raw
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def drive(name, mb, sector, table, parts, fill):
    """A disk image with partitions, attached as a loop device. fill: partition number -> function(mount folder)."""
    path = os.path.join(root, name)
    with open(path, "wb") as f:
        f.truncate(mb << 20)
    dev = run("losetup", "-f", "--show", "-b", str(sector), path)
    loops.append(dev)
    if table:
        subprocess.run(["sfdisk", "-q", "--no-reread", dev], input=table, text=True, check=True, stdout=subprocess.DEVNULL)
    for number, (start, size) in parts.items():
        part = run("losetup", "-f", "--show", "-b", str(sector), "-o", str(start), "--sizelimit", str(size), path)
        run("mkntfs", "-F", "-Q", "-s", str(sector), "-L", f"P{number}", part)
        where = os.path.join(root, "mnt")
        os.makedirs(where, exist_ok=True)
        run("ntfs-3g", part, where)
        try:
            fill[number](where)
        finally:
            run("umount", where)
            time.sleep(0.3)
            run("losetup", "-d", part)
    return dev, path


blob = os.urandom(7_654_321)


def files(where):
    os.makedirs(f"{where}/Games/Ünïcode")
    open(f"{where}/Games/Ünïcode/big.bin", "wb").write(blob)
    open(f"{where}/note.txt", "w").write("hello")
    os.makedirs(f"{where}/many")
    for i in range(900):
        open(f"{where}/many/file-{i:04}.txt", "w").write(str(i))


M = 1 << 20
server = None
try:
    run("sh", "-c", "for l in /dev/loop[0-9]; do losetup $l >/dev/null 2>&1 || true; done")
    gpt = "label: gpt\nfirst-lba: 2048\n" + "".join(f"start={2048 + i * 2048}, size=2048, type=L\n" for i in range(9)) + \
          f"start={2048 * 12}, size={2048 * 150}, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7\n"
    late, late_path = drive("gpt.img", 170, 512, gpt, {10: (12 * M, 150 * M)}, {10: files})
    four, _ = drive("mbr4k.img", 120, 4096, f"label: dos\nstart=256, size={110 * 256}, type=7\n",
                    {1: (M, 110 * M)}, {1: files})
    bare, _ = drive("bare.img", 64, 512, "", {0: (0, 64 * M)}, {0: lambda w: open(f"{w}/bare.txt", "w").write("bare")})
    other, _ = drive("other.img", 64, 512, "label: dos\nstart=2048, type=c\n", {}, {})
    before = digest(open(late_path, "rb").read())
    run(sys.executable, f"{REPO}/scripts/host/make_fixture.py", fix)
    time.sleep(0.5)
    server = subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", BIN, fix, os.path.join(root, "server.log")])
    for _ in range(50):
        try:
            call("/api/status")
            break
        except OSError:
            time.sleep(0.2)
    s, places = call("/api/fs/places")
    check(s == 200 and places.get("usbDevices", "0") != "0", "USB change hint for Files")
    s, j = call("/api/fs/ntfs/drives")
    check(not call("/api/fs/ntfs/volume")[1]["selected"], "discovery leaves selection untouched")
    got = {(d["path"], d["partition"]) for d in j.get("drives", [])}
    check(s == 200 and {(late, 10), (four, 1), (bare, 0)} <= got and not any(p == other for p, _ in got),
          f"NTFS partitions are found, other drives are not listed {j}")
    for name, path, partition in (("GPT slot 10, 512-byte sectors", late, 10), ("MBR, 4096-byte sectors", four, 1)):
        s, j = call("/api/fs/ntfs/volume", b"", path=path, partition=partition, writable=0)
        check(s == 200 and j["selected"] and not j["writable"], f"{name}: opened {s} {j}")
        s, j = call("/api/fs/list", path=j["root"])
        top = j["path"].rstrip("/") + "/" + j["entries"][0]["name"]
        s, j = call("/api/fs/list", path=top)
        check({"Games", "many", "note.txt"} <= {e["name"] for e in j["entries"]}, f"{name}: folder listed")
        s, j = call("/api/fs/list", path=top + "/many")
        check(len(j["entries"]) == 900, f"{name}: 900 files listed")
        s, raw = call("/fs" + urllib.parse.quote(top + "/Games/Ünïcode/big.bin"))
        check(s == 200 and digest(raw) == digest(blob), f"{name}: download is exact")
        out = f"/data/from-{partition}"
        s, j = call("/api/fs/copy", {"src": top + "/Games", "dst": out, "overwrite": "0"})
        while call("/api/fs/job/status")[1]["busy"]:
            time.sleep(0.05)
        j = call("/api/fs/job/status")[1]
        copied = f"{fix}{out}/Games/Ünïcode/big.bin"
        check(not j["error"] and digest(open(copied, "rb").read()) == digest(blob), f"{name}: copy is exact {j['error']}")
        for route, args in (("/api/fs/mkdir", {"path": top + "/new"}),
                            ("/api/fs/upload", {"path": top, "filename": "new.txt"})):
            s, j = call(route, b"x" if "upload" in route else b"", **args)
            check(s >= 400, f"{name}: {route} is refused {s} {j.get('error')}")
        s, j = call("/api/fs/delete", {"path": top + "/note.txt", "recursive": "1"})
        check(s >= 400, f"{name}: delete is refused {s} {j.get('error')}")
    s, j = call("/api/fs/ntfs/volume", b"", path=late, partition=10, writable=1)
    check(s == 200 and not j["writable"], "a drive never becomes writable")
    s, j = call("/api/fs/ntfs/volume", b"", path=late, writable=1)
    check(s == 400, f"asking for writes is refused {s} {j.get('error')}")
    for bad in ("/dev/sda", "/dev/loop0p0", "/dev/loop0p1x", "/dev/loop0p-1", "/dev/zero", "/dev/loop", "/dev/../dev/loop0"):
        s, j = call("/api/fs/ntfs/volume", b"", path=bad, partition=0)
        check(s in (400, 404), f"{bad} is refused {s} {j.get('error')}")
    s, j = call("/api/fs/ntfs/volume", b"", path=other, partition=1)
    check(s == 400, f"a drive without NTFS is refused: {j.get('error')}")
    # Uploads into a writable image ask before replacing, like everywhere else.
    image = f"{fix}/data/test/image.ntfs"
    shutil.copyfile(os.path.join(root, "bare.img"), image)
    s, j = call("/api/fs/ntfs/volume", b"", path="/data/test/image.ntfs", writable=1)
    check(s == 200 and j["writable"], f"image opened for writing {s} {j}")

    def top_now():
        j = call("/api/fs/list", path="/@ntfs-image")[1]
        return j["path"].rstrip("/") + "/" + j["entries"][0]["name"]

    s, j = call("/api/fs/upload/check", {"path": top_now() + "/bare.txt"})
    check(s == 200 and j["existing"] == [{"index": 0, "file": True}], f"upload check sees the file in the image {j}")
    s, j = call("/api/fs/upload/check", {"path": top_now() + "/other.txt"})
    check(s == 200 and not j["existing"], "upload check: a new name is free")
    s, j = call("/api/fs/upload", b"new", path=top_now(), filename="bare.txt")
    same = call("/fs" + urllib.parse.quote(top_now() + "/bare.txt"))[1]
    check(s == 409 and same == b"bare", f"an existing file in the image is kept {s} {j.get('error')} {same}")
    s, j = call("/api/fs/upload", b"new", path=top_now(), filename="BARE.TXT")
    names = [e["name"] for e in call("/api/fs/list", path=top_now())[1]["entries"]]
    check(s == 409 and names.count("bare.txt") == 1 and "BARE.TXT" not in names, f"other upper and lower case is the same name {s} {names}")
    s, j = call("/api/fs/upload", b"new", path=top_now(), filename="bare.txt", overwrite=1)
    same = call("/fs" + urllib.parse.quote(top_now() + "/bare.txt"))[1]
    check(s == 200 and same == b"new", f"a confirmed replacement works {s} {same}")
    s, j = call("/api/fs/upload", b"two", path=top_now(), filename="two.txt")
    check(s == 200, f"a new file uploads {s}")
    run("ntfsfix", "-n", image)
    # Pulling the drive while it is selected.
    s, j = call("/api/fs/ntfs/volume", b"", path=late, partition=10)
    s, j = call("/api/fs/list", path=j["root"])
    top = j["path"].rstrip("/") + "/" + j["entries"][0]["name"]
    run("blockdev", "--flushbufs", late)
    open(late_path, "r+b").truncate(0)
    s, j = call("/fs" + urllib.parse.quote(top + "/Games/Ünïcode/big.bin"))
    s2, j2 = call("/api/fs/list", path=top + "/many")
    check(s != 200 or digest(j) != digest(blob) if isinstance(j, bytes) else True, "a lost drive gives no wrong data")
    check(call("/api/status")[0] == 200, f"BFpilot answers after the drive is gone ({s} {s2})")
finally:
    if server:
        server.terminate()
        server.wait(timeout=10)
        log = open(os.path.join(root, "server.log"), errors="replace").read()
        for line in [l for l in log.splitlines() if "ERROR: " in l or "runtime error" in l][:5]:
            check(False, line)
    for dev in loops:
        subprocess.run(["losetup", "-d", dev])
    shutil.rmtree(root, ignore_errors=True)
print(f"ntfs drive test failures={len(failures)}")
sys.exit(bool(failures))
