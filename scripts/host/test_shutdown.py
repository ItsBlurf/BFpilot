#!/usr/bin/env python3
"""Host test for Exit and reload while other requests are active.

Usage: test_shutdown.py BIN FIXTURE_ROOT REPO (starts the server itself)
"""
import http.client
import json
import os
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

BIN, FIX, REPO = sys.argv[1:4]
BASE = "http://127.0.0.1:5905"
TOKEN = "/api/control/shutdown?token=bs5fm-local-reload"
HOME_LOG = os.path.join(os.environ["BFPILOT_FAKE_DIR"], "home.log")
failures = []
servers = []


def check(cond, label):
    print(("ok   " if cond else "FAIL ") + label, flush=True)
    if not cond:
        failures.append(label)


def get(path, post=False, timeout=10):
    request = urllib.request.Request(BASE + path, data=b"" if post else None)
    try:
        with urllib.request.urlopen(request, timeout=timeout) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def status():
    try:
        code, answer = get("/api/status", timeout=2)
        return answer if code == 200 else None  # 409 while it shuts down
    except (OSError, ValueError):
        return None


def spawn():
    servers.append(subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", BIN, FIX,
                                     f"{FIX}/../shutdown-{len(servers)}.log"]))
    return servers[-1]


def wait(test, seconds):
    end = time.time() + seconds
    while time.time() < end:
        value = test()
        if value:
            return value
        time.sleep(0.05)
    return None


def stalled_request():
    """A request that stays active: the body never arrives."""
    s = socket.create_connection(("127.0.0.1", 5905))
    s.sendall(b"POST /api/fs/upload?path=/data/stalled.bin HTTP/1.1\r\nHost: x\r\n"
              b"X-BFpilot-Action: extras\r\nContent-Length: 1000000\r\n\r\nabc")
    time.sleep(0.4)
    return s


time.sleep(0.5)
assert not os.path.lexists(HOME_LOG), "use a fresh fake directory"
first = spawn()
check(wait(status, 10), "server started")
time.sleep(6)  # let startup work finish

held = stalled_request()
began = time.time()
code, answer = get(TOKEN + "&home=1", post=True)
took = time.time() - began
check(code == 409 and "active" in answer.get("error", ""), f"Exit refused while a request runs ({answer})")
check(0.4 < took < 0.95, f"refusal fits the reload timeout ({took:.2f} s)")
check(status() is not None, "server works again after a refused Exit")
began = time.time()
code, answer = get(TOKEN + "&force=1", post=True)
check(code == 200 and answer.get("ok"), "forced Exit accepted while a request is stuck")
gone = wait(lambda: first.poll() is not None, 20)
check(gone and first.returncode == 0, f"forced Exit ended the process ({time.time() - began:.1f} s)")
check(not os.path.exists(HOME_LOG), "Exit without home=1 leaves the screen alone")
held.close()

first = spawn()
check(wait(status, 10), "server started again")
time.sleep(6)
old_pid = status()["pid"]
polling = True


def poll():
    while polling:
        try:
            get("/api/fs/list?path=/data", timeout=2)
        except (OSError, ValueError):
            time.sleep(0.02)


threads = [threading.Thread(target=poll, daemon=True) for _ in range(3)]
for t in threads:
    t.start()
held = stalled_request()
threading.Timer(3.0, held.close).start()  # like the request that launched the new copy
second = spawn()
new = wait(lambda: (lambda s: s if s and s["pid"] != old_pid else None)(status()), 25)
polling = False
for t in threads:
    t.join()
check(new is not None, "reload takes over while a page polls and a request finishes late")
check(wait(lambda: first.poll() is not None, 5), "old copy ended after the reload")
check(second.poll() is None, "new copy keeps running")

# The saved search index is still good after a restart.
time.sleep(6)


def index():
    return get("/api/fs/search/status")[1]


get("/api/fs/search/rebuild?root=/data")
built = wait(lambda: (lambda i: i if not i["running"] else None)(index()), 60)
check(built and built["entries"] and not built["stale"], "search index built")
get(TOKEN + "&home=1", post=True)
check(wait(lambda: second.poll() is not None, 20), "clean Exit")
check(os.path.exists(HOME_LOG), "Exit on the console shows the home screen")
spawn()
check(wait(status, 10), "server started with the saved index")
again = index()
check(again["entries"] == built["entries"] and not again["stale"],
      f"saved index is not marked stale after a restart ({again['entries']} {again['stale']})")
# A different peer must never trigger the console-only home action.
with open(HOME_LOG) as log:
    before = log.read()
check(before.splitlines() == ["home"], "only a successful console exit requested Home")
time.sleep(2)
other = http.client.HTTPConnection("127.0.0.1", 5905, timeout=10, source_address=("127.0.0.2", 0))
other.request("POST", TOKEN + "&home=1", body=b"")
reply = other.getresponse()
check(reply.status == 200 and json.load(reply)["shutdown"], "remote Exit accepted")
other.close()
check(wait(lambda: servers[-1].poll() is not None, 10), "remote Exit completed")
with open(HOME_LOG) as log:
    check(log.read() == before, "remote Exit cannot switch the TV to Home")
for s in servers:
    s.terminate()
    s.wait(timeout=10)
print(f"shutdown test failures={len(failures)}")
sys.exit(bool(failures))
