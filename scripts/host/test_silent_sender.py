#!/usr/bin/env python3
"""BFpilot keeps working when the PC that sent it stays connected but reads nothing.

Usage (root, own network and mount namespace, WSL): test_silent_sender.py BIN REPO
"""
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request

BIN, REPO = sys.argv[1:3]
BASE = "http://127.0.0.1:5905"


def call(route):
    with urllib.request.urlopen(BASE + route, timeout=5) as reply:
        return json.loads(reply.read())


root = tempfile.mkdtemp(prefix="bf-silent-", dir="/tmp")
fix = os.path.join(root, "fix")
subprocess.run([sys.executable, f"{REPO}/scripts/host/make_fixture.py", fix], check=True, stdout=subprocess.DEVNULL)
sender, output = socket.socketpair()
output.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 32768)
mounts = "".join(f"mount --rbind {fix}/{d} /{d}; " for d in ("data", "user", "mnt", "system_data"))
server = subprocess.Popen(["unshare", "-m", "--propagation", "private", "sh", "-c", f'{mounts}exec "{BIN}"'],
                          stdout=output, stderr=output)
output.close()
answered = 0
try:
    for _ in range(60):
        try:
            call("/api/status")
            break
        except OSError:
            time.sleep(0.2)
    try:
        for answered in range(1, 1001):  # each one writes a log line
            call("/api/fs/shortcut/add?path=/data&label=Data")
    except OSError as error:
        print("stopped answering:", error)
    seen = len(sender.recv(1 << 20))
finally:
    server.kill()
    server.wait(timeout=10)
shutil.rmtree(root)
ok = answered == 1000 and seen > 0
print(f"{'ok  ' if ok else 'FAIL'} {answered} of 1000 requests answered, {seen} bytes of log kept for the sender")
sys.exit(not ok)
