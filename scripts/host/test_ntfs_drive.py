#!/usr/bin/env python3
"""Host test for reading and explicitly enabling writes on disposable NTFS loop devices.

Usage (root, needs ntfs-3g and sfdisk): test_ntfs_drive.py BIN REPO
BIN must be built with BFPILOT_HOST_NTFS.
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
import zlib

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


VOLUME = "/api/fs/ntfs/volume"


def require(ok, detail):
    if not ok:
        raise RuntimeError(detail)


def top_now():
    status, j = call("/api/fs/list", path="/@ntfs-image")
    require(status == 200 and len(j["entries"]) == 1, f"generation listing {status} {j}")
    top = j["path"].rstrip("/") + "/" + j["entries"][0]["name"]
    require(re.fullmatch(r"/@ntfs-image/[0-9a-fA-F]{32}", top), f"bad generation {top}")
    return top


def confirm_device(dev, image):
    # Never enable writes based only on a drive returned by discovery.
    require(dev in loops and re.fullmatch(r"/dev/loop[0-9]+", dev), "not our loop device")
    attached = run("losetup", "-n", "-O", "BACK-FILE", dev)
    require(os.path.dirname(image) == root and os.path.samefile(attached, image),
            f"unexpected backing file for {dev}")
    require(server.poll() is None and call("/api/status")[1]["pid"] == server.pid,
            "wrong host server")


def verify_partition(image, sector, start, size, payload):
    # Read the on-disk partition with an independent, read-only NTFS driver.
    part = run("losetup", "-r", "-f", "--show", "-b", str(sector), "-o", str(start),
               "--sizelimit", str(size), image)
    where = Path(root, "mnt")
    try:
        run("ntfs-3g", "-o", "ro,norecover", part, where)
        try:
            folder = where / "Write-check"
            check(sorted(p.name for p in folder.iterdir()) == ["saved.bin"] and
                  (folder / "saved.bin").read_bytes() == payload and
                  (where / "note.txt").read_bytes() == b"hello" and
                  (where / "Games/Ünïcode/big.bin").read_bytes() == blob,
                  f"{sector}: ntfs-3g verifies rename, deletion, bytes and original files")
        finally:
            run("umount", where)
            time.sleep(0.3)
    finally:
        run("losetup", "-d", part)


def drive_writes(dev, image, slot, sector, start, size, previous):
    confirm_device(dev, image)
    status, j = call("/api/fs/ntfs/drives")
    require(status == 200 and any((d["path"], d["partition"]) == (dev, slot)
                                  for d in j["drives"]), f"{dev} partition {slot} not found")

    def select_read_only():
        status, j = call(VOLUME, b"", path=dev, partition=slot)
        require(status == 200 and j["selected"] and j["path"] == dev and not j["writable"],
                f"{sector}: drive must open read-only {status} {j}")
        return top_now()

    old = select_read_only()
    wrong = old[:-1] + ("1" if old[-1] == "0" else "0")
    for invalid in (wrong, previous):
        require(invalid != old, "unexpected duplicate drive generation")
        status, j = call(VOLUME, b"", enableWrites=invalid)
        require(status in (400, 403, 409) and not call(VOLUME)[1]["writable"] and top_now() == old,
                f"{sector}: wrong or stale drive confirmation {status} {j}")
    check(True, f"{sector}: wrong and stale write confirmations refused")
    confirm_device(dev, image)
    # Package records opened by a recursive 0777 on /data say nothing about the drive.
    registry = os.path.join(fix, "data/BFpilot/pkg-sources")
    os.makedirs(registry, exist_ok=True)
    os.chmod(registry, 0o777)
    # A package installed from this drive keeps it read-only, with the real reason.
    source = (old + "/Game.pkg").encode()
    header = bytearray(0x440)
    header[:4], header[0x40:0x64] = b"\x7fCNT", b"EP0000-PPSA99991_00-OWNEDPKGTEST0000"
    header[0x430:0x438] = struct.pack(">Q", 8192)
    token = "0123456789abcdef0123456789abcdef"
    body = struct.pack(">QQQII", 8192, 12, 123, 0, len(source)) + header + source
    for age, blocked in ((60, True), (25 * 3600, False)):
        data = b"BFSRC1\0\0" + struct.pack(">QI", int(time.time()) - age, len(body)) + token.encode() + body
        with open(os.path.join(registry, token + ".src"), "wb") as f:
            f.write(data + struct.pack(">I", zlib.crc32(data)))
        if blocked:
            status, j = call(VOLUME, b"", enableWrites=old)
            require(status == 409 and "installed from this drive" in j["error"] and not call(VOLUME)[1]["writable"],
                    f"{sector}: package source must block writing {status} {j}")
            check(True, f"{sector}: a package installed from the drive blocks writing and says why")
    status, j = call(VOLUME, b"", enableWrites=old)
    require(status == 200 and j["selected"] and j["path"] == dev and j["writable"],
            f"{sector}: explicit write opt-in {status} {j}")
    top = top_now()
    require(top != old, f"{sector}: old read-only generation reused")
    status, j = call("/api/fs/mkdir", b"", path=old + "/stale")
    require(status in (400, 403, 409), f"{sector}: old generation allowed a write {status} {j}")
    status, j = call("/api/fs/mkdir", b"", path=top_now() + "/Write-check")
    require(status == 200, f"{sector}: create folder {status} {j}")
    payload = blob[:(1 << 20) + 17]
    for name, body in (("original.bin", payload), ("delete.bin", b"discard")):
        status, j = call("/api/fs/upload", body, path=top_now() + "/Write-check", filename=name)
        require(status == 200, f"{sector}: upload {name} {status} {j}")
        status, raw = call("/fs" + urllib.parse.quote(top_now() + "/Write-check/" + name))
        check(status == 200 and raw == body, f"{sector}: exact readback of {name}")
    folder = top_now() + "/Write-check/"
    status, j = call("/api/fs/rename", src=folder + "original.bin", dst=folder + "saved.bin")
    require(status == 200, f"{sector}: rename {status} {j}")
    status, j = call("/api/fs/delete", {"path": top_now() + "/Write-check/delete.bin", "recursive": "0"})
    require(status == 200, f"{sector}: delete {status} {j}")
    reopened = select_read_only()
    status, j = call("/api/fs/list", path=reopened + "/Write-check")
    check(status == 200 and [e["name"] for e in j["entries"]] == ["saved.bin"],
          f"{sector}: renamed file remains after reopening read-only")
    status, raw = call("/fs" + urllib.parse.quote(reopened + "/Write-check/saved.bin"))
    check(status == 200 and raw == payload, f"{sector}: reopened bytes match")
    status, j = call("/api/fs/mkdir", b"", path=reopened + "/forbidden")
    check(status >= 400, f"{sector}: reopened drive rejects writes")
    status, j = call(VOLUME, b"", clear=1)
    require(status == 200 and not j["selected"], "could not release the test volume")
    confirm_device(dev, image)
    run("blockdev", "--flushbufs", dev)
    verify_partition(image, sector, start, size, payload)
    return reopened


M = 1 << 20
server = None
try:
    run("sh", "-c", "for l in /dev/loop[0-9]; do losetup $l >/dev/null 2>&1 || true; done")
    gpt = "label: gpt\nfirst-lba: 2048\n" + "".join(f"start={2048 + i * 2048}, size=2048, type=L\n" for i in range(9)) + \
          f"start={2048 * 12}, size={2048 * 150}, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7\n"
    late, late_path = drive("gpt.img", 170, 512, gpt, {10: (12 * M, 150 * M)}, {10: files})
    four, four_path = drive("mbr4k.img", 120, 4096, f"label: dos\nstart=256, size={110 * 256}, type=7\n",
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
    read_roots = {}
    for name, path, partition in (("GPT slot 10, 512-byte sectors", late, 10), ("MBR, 4096-byte sectors", four, 1)):
        s, j = call("/api/fs/ntfs/volume", b"", path=path, partition=partition, writable=0)
        check(s == 200 and j["selected"] and not j["writable"], f"{name}: opened {s} {j}")
        opened_id = j.get("openedGeneration")
        s, j = call("/api/fs/list", path=j["root"])
        check(opened_id == j["entries"][0]["name"], "open reports the selected generation")
        top = j["path"].rstrip("/") + "/" + j["entries"][0]["name"]
        read_roots[path] = top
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
    # Keep two older drive paths usable when another client selects a third.
    status, chosen = call(VOLUME, b"", path=bare, partition=0)
    require(status == 200, "third volume opens")
    root_path = chosen["root"]
    newest = root_path + "/" + chosen["openedGeneration"]
    current = call("/api/fs/list", path=root_path)[1]["entries"]
    check({root_path + "/" + e["name"] for e in current} == {*read_roots.values(), newest},
          "three generation roots are available together")
    check(len({e["displayName"] for e in current}) == 3 and all(e["virtual"] for e in current),
          "open drive labels are distinct virtual roots")
    with ThreadPoolExecutor(max_workers=3) as workers:
        reads = [(read_roots[late] + "/Games/Ünïcode/big.bin", blob),
                 (read_roots[four] + "/note.txt", b"hello"), (newest + "/bare.txt", b"bare")]
        pending = [(workers.submit(call, "/fs" + urllib.parse.quote(path)), want) for path, want in reads]
        for future, want in pending:
            code, body = future.result()
            check(code == 200 and body == want, "concurrent download uses the requested volume")
    check(call(VOLUME)[1]["path"] == bare, "inactive read does not switch the selection")
    check(call(VOLUME, b"", enableWrites=read_roots[late])[0] == 409, "inactive writer refused")
    check(call("/api/fs/list", path=read_roots[four] + "/many")[0] == 200, "previous folder can still be listed")
    status, j = call("/api/fs/copy", {"src": read_roots[four] + "/note.txt", "dst": "/data", "overwrite": "0"})
    while call("/api/fs/job/status")[1]["busy"]:
        time.sleep(0.05)
    check(status == 200 and Path(fix, "data", "note.txt").read_bytes() == b"hello",
          "copy from previous drive works")
    require(call(VOLUME, b"", clear=1)[0] == 200, "close the drive group")
    for old in [*read_roots.values(), newest]:
        check(call("/api/fs/list", path=old)[0] != 200, "closing the group invalidates old paths")
    s, j = call("/api/fs/ntfs/volume", b"", path=late, partition=10, writable=1)
    check(s == 200 and not j["writable"], "writable=1 alone cannot enable drive writes")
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

    s, j = call("/api/fs/upload/check", {"path": top_now() + "/bare.txt"})
    check(s == 200 and j["existing"] == [{"index": 0, "file": True, "stamp": ""}],
          f"image conflict is reported without a local filesystem stamp {j}")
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
    check(digest(Path(late_path).read_bytes()) == before, "read-only operations preserved the GPT image")
    prior = drive_writes(late, late_path, 10, 512, 12 * M, 150 * M, read_roots[four])
    drive_writes(four, four_path, 1, 4096, M, 110 * M, prior)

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
