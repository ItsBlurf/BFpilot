#!/usr/bin/env python3
"""A drive that is not mounted is never written to: its folder is the console's RAM disk.

Usage (root, own network and mount namespace, WSL): test_drive_guard.py BIN REPO
"""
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
MISSING = "The drive is not connected."
failures = []


def check(ok, label):
    print(("ok   " if ok else "FAIL ") + label, flush=True)
    if not ok:
        failures.append(label)


def call(route, data=None):
    body = urllib.parse.urlencode(data).encode() if isinstance(data, dict) else data
    try:
        with urllib.request.urlopen(urllib.request.Request(BASE + route, data=body), timeout=10) as reply:
            return json.loads(reply.read())
    except urllib.error.HTTPError as error:
        return json.loads(error.read())


def job(route, data):
    started = call(route, data)
    if not started["ok"]:
        return started["error"]
    for _ in range(200):
        state = call("/api/fs/job/status")
        if not state["busy"]:
            return state["error"]
        time.sleep(0.05)
    return "still busy"


root = tempfile.mkdtemp(prefix="bf-drive-", dir="/tmp")
fix = os.path.join(root, "fix")
subprocess.run([sys.executable, f"{REPO}/scripts/host/make_fixture.py", fix], check=True, stdout=subprocess.DEVNULL)
shutil.rmtree(fix + "/mnt")
os.mkdir(fix + "/mnt")
subprocess.run(["mount", "-t", "tmpfs", "none", fix + "/mnt"], check=True)
for name in ("usb0", "usb1"):
    os.mkdir(f"{fix}/mnt/{name}")
subprocess.run(["mount", "-t", "tmpfs", "-o", "size=20m", "none", fix + "/mnt/usb0"], check=True)
os.makedirs(fix + "/data/save")
open(fix + "/data/save/game.sav", "wb").write(b"precious")
server = subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", BIN, fix, os.path.join(root, "log")])
try:
    for _ in range(60):
        try:
            call("/api/status")
            break
        except OSError:
            time.sleep(0.2)
    for target in ("/mnt/usb1", "/mnt/usb1/new", "/mnt//usb1/new", "/mnt/./usb7", "/mnt/ext0/games"):
        for verb in ("copy", "move"):
            error = job(f"/api/fs/{verb}", {"src": "/data/save", "dst": target})
            check(error == MISSING, f"{verb} to {target}: {error!r}")
    check(call("/api/fs/mkdir?path=/mnt/usb1/new").get("error") == MISSING, "new folder is refused")
    check(call("/api/fs/upload?path=/mnt/usb1&filename=a.txt", b"hello").get("error") == MISSING, "upload is refused")
    error = job("/api/fs/delete", {"path": "/mnt/usb1", "recursive": "1"})
    check(error.startswith("This is a whole drive.") and os.path.isdir(fix + "/mnt/usb1"), f"the empty slot stays: {error!r}")
    check(open(fix + "/data/save/game.sav", "rb").read() == b"precious", "the original is untouched")
    left = [f for d, _, names in os.walk(fix + "/mnt") for f in names]
    check(not left and not os.path.exists(fix + "/mnt/usb1/new"), "nothing was written to the RAM disk")
    check(job("/api/fs/move", {"src": "/data/save", "dst": "/mnt/usb0/new"}) == "" and
          open(fix + "/mnt/usb0/new/save/game.sav", "rb").read() == b"precious", "a connected drive still works")
finally:
    server.terminate()
    server.wait(timeout=10)
    subprocess.run(["umount", fix + "/mnt/usb0", fix + "/mnt"], check=True)
shutil.rmtree(root)
print(f"Drive guard test failures={len(failures)}")
sys.exit(bool(failures))
