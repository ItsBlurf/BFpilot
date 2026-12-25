#!/usr/bin/env python3
"""A damaged upload record, as after a power cut, must not refuse later uploads.

Usage (root, own network and mount namespace, WSL): test_upload_receipts.py BIN REPO
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

BIN, REPO = sys.argv[1:3]
BASE = "http://127.0.0.1:5905"
failures = []


def check(ok, label):
    print(("ok   " if ok else "FAIL ") + label, flush=True)
    if not ok:
        failures.append(label)


def call(route, data=None):
    try:
        with urllib.request.urlopen(urllib.request.Request(BASE + route, data=data), timeout=10) as reply:
            return json.loads(reply.read())
    except urllib.error.HTTPError as error:
        return json.loads(error.read())


def upload(number):
    return call(f"/api/fs/upload?path=/data/up&filename={number}.txt&uploadId={number:032x}", b"hello")


root = tempfile.mkdtemp(prefix="bf-receipt-", dir="/tmp")
fix = os.path.join(root, "fix")
subprocess.run([sys.executable, f"{REPO}/scripts/host/make_fixture.py", fix], check=True, stdout=subprocess.DEVNULL)
store = fix + "/data/BFpilot/upload-receipts"
damage = {"changed byte": lambda b: b[:100] + bytes([b[100] ^ 1]) + b[101:], "empty": lambda b: b"",
          "zeros": lambda b: bytes(len(b)), "cut short": lambda b: b[:512], "intact": lambda b: b}
number = 0
for name, change in damage.items():
    server = subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", BIN, fix, os.path.join(root, "log")])
    try:
        for _ in range(60):
            try:
                call("/api/status")
                break
            except OSError:
                time.sleep(0.2)
        if number:
            known = call(f"/api/fs/upload/status?uploadId={number:032x}").get("state")
            check(known == "unknown", f"{last}: the damaged record proves nothing ({known})")
        for _ in range(2):
            number += 1
            reply = upload(number)
            check(reply["ok"], f"upload {number} ({reply.get('error', 'saved')})")
        first = call(f"/api/fs/upload/status?uploadId={number - 1:032x}")["state"]
        check(first == "complete", "an intact record still works")
    finally:
        server.terminate()
        server.wait(timeout=10)
    newest = max((os.path.join(store, f) for f in os.listdir(store)),
                 key=lambda p: int.from_bytes(open(p, "rb").read(8), "little"))
    data = open(newest, "rb").read()
    last = name
    if name != "intact":
        open(newest, "wb").write(change(data))
shutil.rmtree(root)
print(f"Upload receipt test failures={len(failures)}")
sys.exit(bool(failures))
