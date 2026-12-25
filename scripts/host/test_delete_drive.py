#!/usr/bin/env python3
"""Deleting the top folder of a drive is refused; its contents can still be deleted.

Usage (root, own network and mount namespace, WSL): test_delete_drive.py BIN REPO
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
WHOLE = "This is a whole drive. Open it to choose what to delete."
failures = []


def check(ok, label):
    print(("ok   " if ok else "FAIL ") + label, flush=True)
    if not ok:
        failures.append(label)


def delete(route, data):
    try:
        with urllib.request.urlopen(BASE + route, urllib.parse.urlencode(data).encode(), 10) as reply:
            json.loads(reply.read())
    except urllib.error.HTTPError as error:
        return json.loads(error.read())["error"]
    for _ in range(200):
        with urllib.request.urlopen(BASE + "/api/fs/job/status", timeout=10) as reply:
            state = json.loads(reply.read())
        if not state["busy"]:
            return state["error"]
        time.sleep(0.05)
    return "still busy"


root = tempfile.mkdtemp(prefix="bf-whole-", dir="/tmp")
fix = os.path.join(root, "fix")
subprocess.run([sys.executable, f"{REPO}/scripts/host/make_fixture.py", fix], check=True, stdout=subprocess.DEVNULL)
drive = fix + "/mnt/usb0"
subprocess.run(["mount", "-t", "tmpfs", "-o", "size=20m", "none", drive], check=True)
os.makedirs(drive + "/games")
for name in ("games/a", "b"):
    open(f"{drive}/{name}", "wb").write(b"1")
server = subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", BIN, fix, os.path.join(root, "log")])
try:
    for _ in range(60):
        try:
            urllib.request.urlopen(BASE + "/api/status", timeout=5).read()
            break
        except OSError:
            time.sleep(0.2)
    for path in ("/mnt/usb0", "/mnt/usb0/", "/mnt/usb0/.", "//mnt//usb0"):
        error = delete("/api/fs/delete", {"path": path, "recursive": "1"})
        check(error == WHOLE, f"delete {path}: {error!r}")
    error = delete("/api/fs/batch", [("verb", "delete"), ("path", "/mnt/usb0/b"), ("path", "/mnt/usb0")])
    check(error == WHOLE, f"delete in a selection: {error!r}")
    check(sorted(os.listdir(drive)) == ["b", "games"] and os.path.exists(drive + "/games/a"), "nothing was deleted")
    check(delete("/api/fs/delete", {"path": "/mnt/usb0/games", "recursive": "1"}) == "" and
          os.listdir(drive) == ["b"], "a folder on the drive can be deleted")
finally:
    server.terminate()
    server.wait(timeout=10)
    subprocess.run(["umount", drive], check=True)
shutil.rmtree(root)
print(f"Whole drive test failures={len(failures)}")
sys.exit(bool(failures))
