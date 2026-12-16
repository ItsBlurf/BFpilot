#!/usr/bin/env python3
"""Host test for Autoload: once per boot, countdown, cancel, manual run, validation.

Starts and restarts the host server itself (a restart is what a BFpilot
reload looks like). Usage: test_autoload.py BIN FIXTURE_ROOT FAKE_DIR REPO
"""
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

BIN, FIX, FAKE, REPO = sys.argv[1:5]
BASE = "http://127.0.0.1:5905"
failures = []
server = None


def check(cond, label):
    print(("ok   " if cond else "FAIL ") + label, flush=True)
    if not cond:
        failures.append(label)


def call(route, post=False, body=None, action="extras", **args):
    url = BASE + route + ("?" + urllib.parse.urlencode(args) if args else "")
    data = body if body is not None else (b"" if post else None)
    req = urllib.request.Request(url, data=data, method="POST" if post else "GET")
    if action:
        req.add_header("X-BFpilot-Action", action)
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def stop():
    global server
    if server:
        server.terminate()
        server.wait(timeout=10)
    server = None
    time.sleep(0.3)


def start():
    global server
    stop()
    server = subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", BIN, FIX, f"{FIX}/../autoload-server.log"])
    for _ in range(50):
        try:
            urllib.request.urlopen(BASE + "/api/status", timeout=2).read()
            return
        except OSError:
            time.sleep(0.2)
    raise SystemExit("server did not start")


def launches():
    p = os.path.join(FAKE, "received.log")
    return len(open(p).read().splitlines()) if os.path.exists(p) else 0


def run_state(want, timeout=20):
    end = time.time() + timeout
    j = {}
    while time.time() < end:
        _, j = call("/api/payloads/autoload")
        if j["run"]["state"] in want:
            return j
        time.sleep(0.2)
    return j


def set_boot(sec):
    with open(os.path.join(FAKE, "boottime"), "w") as f:
        f.write(f"{sec} 0\n")


loader = subprocess.Popen(["python3", f"{REPO}/scripts/host/fake_elfldr.py", FAKE, "9021"], stdout=subprocess.DEVNULL)
start()
# ---- validation
for body, label in ((b"{", "bad JSON"), (b'{"entries":[{"name":"../x.elf"}]}', "path in name"),
                    (b'{"entries":[{"name":"one.elf"},{"name":"one.elf"}]}', "duplicate payload"),
                    (b'{"entries":[{"name":"notes.txt"}]}', "non-payload"),
                    (b'{"entries":[{"name":"BFpilot.elf"}]}', "BFpilot itself"),
                    (b'{"entries":[{"name":"a.elf","delay_ms":61000}]}', "delay too long"),
                    (b'{"entries":[{"name":"a.elf","delay_ms":-1}]}', "negative delay"),
                    (b'{"wait_ms":500,"entries":[]}', "a wait too short to cancel"), (b'{"wait_ms":61000,"entries":[]}', "a wait too long"),
                    (json.dumps({"entries": [{"name": f"p{i}.elf"} for i in range(17)]}).encode(), "17 entries")):
    s, j = call("/api/payloads/autoload/save", post=True, body=body)
    check(s == 400, f"save rejects {label}")
s, j = call("/api/payloads/autoload/save", post=True, body=b"{}", action="")
check(s == 403, "save needs the action header")
s, j = call("/api/payloads/autoload")
check(j["config"]["wait_ms"] == 3000 and j["limits"]["wait_min_ms"] == 1000, "waits 3 seconds by default")
check(s == 200 and j["config"]["entries"] == [] and j["run"]["state"] == "idle", "empty config by default")
s, j = call("/api/payloads/autoload/run", post=True)
check(s == 400, "manual run of an empty list refused")

# ---- library payloads for the list
for name in ("hello.elf", "tool.bin"):
    call("/api/payloads/import", post=True, path=f"/data/test/payload-src/{name}", mode="replace")
before = launches()
duplicate = {"enabled": True, "entries": [{"name": "hello.elf"}, {"name": "hello.elf"}, {"name": "tool.bin"}]}
json.dump(duplicate, open(os.path.join(FIX, "data/BFpilot/autoload.json"), "w"))
_, j = call("/api/payloads/autoload")
check(j["config_error"] and len(j["config"]["entries"]) == 3, "existing duplicates remain visible for correction")
s, _ = call("/api/payloads/autoload/run", post=True)
check(s == 400 and launches() == before, "saved duplicate list sends nothing")
cfg = {"enabled": True, "entries": [{"name": "hello.elf", "delay_ms": 0}, {"name": "gone.elf", "delay_ms": 0},
                                     {"name": "tool.bin", "delay_ms": 1000, "enabled": True},
                                     {"name": "script.js", "enabled": False}]}
s, j = call("/api/payloads/autoload/save", post=True, body=json.dumps(cfg).encode())
check(s == 200, "valid list saved")
_, j = call("/api/payloads/autoload")
exists = {e["name"]: e["exists"] for e in j["config"]["entries"]}
check(exists == {"hello.elf": True, "gone.elf": False, "tool.bin": True, "script.js": False}, "page sees missing files")


# ---- manual run (no countdown, no boot marker)
before = launches()
s, j = call("/api/payloads/autoload/run", post=True)
check(s == 200, "manual run starts")
s2, _ = call("/api/payloads/autoload/run", post=True)
check(s2 == 409, "second run while running refused")
j = run_state({"done", "failed", "cancelled"})
items = {i["name"]: i["status"] for i in j["run"]["items"]}
check(items == {"hello.elf": "sent", "gone.elf": "missing", "tool.bin": "sent", "script.js": "off"},
      f"manual run statuses {items}")
check(launches() == before + 2, "two payloads sent")
check(not os.path.exists(os.path.join(FIX, "data/BFpilot/autoload-state.json")), "manual run leaves the boot marker alone")

# ---- boot run
set_boot(1797000000)
before = launches()
start()
j = run_state({"countdown"}, 5)
check(j["run"]["state"] == "countdown" and 0 < j["run"]["countdown_ms"] <= 3000, "countdown after start")
check(launches() == before, "nothing launched during the countdown")
check(call("/api/control/shutdown", post=True, token="bs5fm-local-reload")[0] == 409,
      "shutdown waits for autoload")
j = run_state({"done", "failed"}, 20)
check(j["run"]["state"] == "done" and launches() == before + 2, "boot run launched the list")
notes = open(os.path.join(FAKE, "notify.log")).read()
check("Autoload finished with problems|" in notes, "a PS5 notification tells how the boot run ended")
marker = json.load(open(os.path.join(FIX, "data/BFpilot/autoload-state.json")))
check(marker["boot_sec"] == 1797000000, "boot marker written")
before = launches()
start()
j = run_state({"skipped"}, 5)
check(j["run"]["state"] == "skipped", "restart on the same boot does not run again")
time.sleep(6)
check(launches() == before, "nothing launched after restart")

# ---- a wait the user chose
set_boot(1797050000)
cfg["wait_ms"] = 8000
call("/api/payloads/autoload/save", post=True, body=json.dumps(cfg).encode())
start()
j = run_state({"countdown"}, 5)
check(6000 < j["run"]["countdown_ms"] <= 8000 and j["config"]["wait_ms"] == 8000, "the chosen wait is used")
call("/api/payloads/autoload/cancel", post=True)
run_state({"cancelled"}, 5)
cfg["wait_ms"] = 3000
call("/api/payloads/autoload/save", post=True, body=json.dumps(cfg).encode())

# ---- cancel during countdown on a new boot
set_boot(1797100000)
before = launches()
start()
run_state({"countdown"}, 5)
s, j = call("/api/payloads/autoload/cancel", post=True)
j = run_state({"cancelled"}, 5)
check(j["run"]["state"] == "cancelled", "countdown cancelled")
time.sleep(6)
check(launches() == before, "cancel launched nothing")
start()
check(run_state({"skipped"}, 5)["run"]["state"] == "skipped", "a cancelled boot is not retried on restart")

# ---- cancel that cannot be recorded says so
set_boot(1797110000)
STATE = os.path.join(FIX, "data/BFpilot/autoload-state.json")
os.mkdir(STATE + ".tmp")
start()
run_state({"countdown"}, 5)
call("/api/payloads/autoload/cancel", post=True)
j = run_state({"cancelled"}, 5)
check("could not be saved" in j["run"]["message"], "unrecorded cancel is reported")
os.rmdir(STATE + ".tmp")

# ---- damaged run record: never launch on a guess
for damaged in ("{broken", "{}"):
    open(STATE, "w").write(damaged)
    before = launches()
    start()
    j = run_state({"failed", "countdown", "done"}, 5)
    check(j["run"]["state"] == "failed" and "damaged" in j["run"]["message"], f"damaged record {damaged!r} stops autoload")
    time.sleep(6)
    check(launches() == before, "nothing launched with a damaged record")
    start()
    check(run_state({"skipped"}, 5)["run"]["state"] == "skipped", "the repaired record counts this start as done")

# ---- disabled
set_boot(1797200000)
cfg["enabled"] = False
call("/api/payloads/autoload/save", post=True, body=json.dumps(cfg).encode())
before = launches()
start()
time.sleep(6.5)
_, j = call("/api/payloads/autoload")
check(j["run"]["state"] == "idle" and j["run"]["message"] == "" and launches() == before, "disabled autoload does nothing")

# ---- loader down: the run reports failures and finishes
cfg["enabled"] = True
call("/api/payloads/autoload/save", post=True, body=json.dumps(cfg).encode())
set_boot(1797300000)
loader.terminate()
loader.wait(timeout=10)
time.sleep(0.3)
start()
j = run_state({"done", "failed"}, 40)
items = {i["name"]: i["status"] for i in j["run"]["items"]}
check(items.get("hello.elf") == "failed" and items.get("tool.bin") == "failed", "loader down reported per entry")
# Corrupt config file is reported and never overwritten.
open(os.path.join(FIX, "data/BFpilot/autoload.json"), "w").write("{broken")
_, j = call("/api/payloads/autoload")
check(j["config_error"] != "" and open(os.path.join(FIX, "data/BFpilot/autoload.json")).read() == "{broken",
      "damaged list reported, file untouched")
stop()
print(f"\n{len(failures)} failures")
sys.exit(1 if failures else 0)
