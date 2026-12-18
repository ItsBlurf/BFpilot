#!/usr/bin/env python3
"""Host test for the feature switches, the embedded file copy and idle connections.

Starts and restarts the host server itself.
Usage: test_features.py BIN FIXTURE_ROOT FAKE_DIR REPO
"""
import http.client
import select
import json
import os
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

BIN, FIX, FAKE, REPO = sys.argv[1:5]
BASE = "http://127.0.0.1:5905"
DATA = os.path.join(FIX, "data/BFpilot")
SETTINGS = os.path.join(DATA, "settings.json")
NAMES = ("packages", "payloads", "storage", "fan")
ROUTES = {"packages": ["/api/packages/list", "/api/packages/folders"],
          "payloads": ["/api/payloads/library", "/api/payloads/autoload", "/api/payloads/catalogs",
                       "/api/payloads/job", "/api/system/processes"],
          "storage": ["/api/storage/titles", "/api/storage/icon?id=PPSA00001"], "fan": []}
ALWAYS = ["/api/settings/prefs", "/api/settings/system", "/api/settings/console", "/api/fs/places",
          "/api/fs/list?path=/data", "/api/status", "/"]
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
            status, text = r.status, r.read()
    except urllib.error.HTTPError as e:
        status, text = e.code, e.read()
    try:
        return status, json.loads(text or b"{}")
    except ValueError:
        return status, {}


def switch(name, on, **more):
    return call("/api/settings/feature", post=True, name=name, enabled=int(on), **more)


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
    server = subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", BIN, FIX, f"{FIX}/../features-server.log"])
    for _ in range(50):
        try:
            urllib.request.urlopen(BASE + "/api/status", timeout=2).read()
            return
        except OSError:
            time.sleep(0.2)
    raise SystemExit("server did not start")


def fake(name, text=None):
    path = os.path.join(FAKE, name)
    if text is None:
        if os.path.exists(path):
            os.remove(path)
    else:
        with open(path, "w") as f:
            f.write(text)


def lines(name):
    path = os.path.join(FAKE, name)
    return len(open(path).read().splitlines()) if os.path.exists(path) else 0


def script():
    return urllib.request.urlopen(BASE + "/features.js").read().decode()


def write_settings(text):
    with open(SETTINGS, "w") as f:
        f.write(text)


# ---- settings files: an old one, a damaged one, one that turns things off
for text, label in ((None, "a new installation"), ('{"notify_jobs":false,"fullscreen":false,"text_size":"large"}', "an old settings file"),
                    ('{"packages":fal', "a damaged settings file"), ('{"packages":"no","fan":3}', "wrong kinds of values")):
    if text is None:
        if os.path.exists(SETTINGS):
            os.unlink(SETTINGS)
    else:
        write_settings(text)
    start()
    _, p = call("/api/settings/prefs")
    check(all(p[n] is False for n in NAMES) and p["copy_mode"] == "paste", f"{label}: Files only and Clipboard")
    check(script().strip() == "window.BFOff = ['packages','payloads','storage','fan',];\nwindow.BFCopy = 'paste';", f"{label}: first paint")
    check(call("/api/packages/list")[0] == 403 and call("/api/payloads/library")[0] == 403
          and call("/api/storage/titles")[0] == 403 and not call("/api/settings/system")[1]["fan"]["on"],
          f"{label}: all four features are off")
write_settings('{"notify_jobs":false,"text_size":"large","payloads":false,"fan":false,"storage":true,"packages":true,"copy_mode":"both"}')
start()
check(script().strip() == "window.BFOff = ['payloads','fan',];\nwindow.BFCopy = 'both';", "the page is told what is off")
_, p = call("/api/settings/prefs")
check(p["text_size"] == "large" and p["notify_jobs"] is False and not p["payloads"] and p["storage"], "other settings are read as before")

# ---- every combination: the right routes answer, and only those
for mask in range(16):
    on = {n: bool(mask >> i & 1) for i, n in enumerate(NAMES)}
    bad = [n for n in NAMES if switch(n, on[n])[0] != 200]
    for n in NAMES:
        for route in ROUTES[n]:
            status, j = call(route)
            if on[n] and (status == 403 or j.get("feature_off")):
                bad.append(route)
            if not on[n] and (status != 403 or j.get("feature_off") != n or "turned off" not in j.get("error", "")):
                bad.append(route)
    bad += [r for r in ALWAYS if call(r)[0] != 200]
    if call("/api/settings/fan", post=True, enabled=0)[0] != (200 if on["fan"] else 403):
        bad.append("fan")
    saved = json.load(open(SETTINGS))
    if any(saved[n] != on[n] for n in NAMES) or saved["text_size"] != "large":
        bad.append("file")
    check(not bad, f"combination {on} {bad}")

# ---- requests that must not change anything
for n in NAMES:
    switch(n, 1)
check(call("/api/settings/feature", post=True, action=None, name="packages", enabled=0)[0] == 403, "needs the action header")
check(call("/api/settings/feature", name="packages", enabled=0)[0] == 404, "needs a POST")
check(switch("files", 0)[0] == 400 and call("/api/settings/feature", post=True, name="packages")[0] == 400 and
      call("/api/settings/feature", post=True, name="packages", enabled=2)[0] == 400, "unknown names and values refused")
check(all(call("/api/settings/prefs")[1][n] for n in NAMES), "still all on")
call("/api/settings/prefs", post=True, text_size="normal")
switch("storage", 0)
call("/api/settings/prefs", post=True, text_size="xlarge")
check(call("/api/settings/prefs")[1]["storage"] is False, "other settings do not turn a feature back on")
start()
check(call("/api/storage/titles")[0] == 403, "off after a restart")
switch("storage", 1)

# ---- Packages: the list is freed and comes back
def packages():
    for _ in range(50):
        j = call("/api/packages/list")[1]
        if not j["scanning"]:
            return j
        time.sleep(0.1)
    return {}


found = len(packages()["packages"])
check(found > 3, "packages found")
for _ in range(20):  # on and off quickly, also while a scan runs
    switch("packages", 0)
    switch("packages", 1)
    call("/api/packages/list", refresh=1)
switch("packages", 0)
switch("packages", 1)
j = packages()
for _ in range(20):
    if j["packages"]:
        break
    time.sleep(0.2)
    j = packages()
check(len(j["packages"]) == found, f"same packages after turning it off and on ({len(j['packages'])} of {found})")
pkg = j["packages"][0]["path"]

# The autoload test stops the fake loader; this one needs it.
time.sleep(0.5)
loader = subprocess.Popen(["python3", f"{REPO}/scripts/host/fake_elfldr.py", FAKE, "9021"], stdout=subprocess.DEVNULL)
time.sleep(0.5)

# ---- Payloads: running work is never cut off; Files keeps opening payloads
for name in ("hello.elf", "tool.bin"):
    call("/api/payloads/import", post=True, path=f"/data/test/payload-src/{name}", mode="replace")
call("/api/payloads/github/repos/add", post=True, repo="fixture/big")
s, j = call("/api/payloads/github/download", post=True, repo="fixture/big", tag="v1", asset="big.elf")
check(s == 200, f"a slow download starts {j}")
s, j = switch("payloads", 0)
check(s == 409 and "download" in j["error"], "refused while a payload downloads")
check(call("/api/payloads/job")[1]["state"] == "running" and call("/api/settings/prefs")[1]["payloads"], "the download goes on, Payloads stays on")
call("/api/payloads/job/cancel", post=True)
for _ in range(50):
    if call("/api/payloads/job")[1]["state"] != "running":
        break
    time.sleep(0.1)
check(switch("payloads", 0)[0] == 200, "turns off after the download ended")
before = lines("received.log")
s, j = call("/api/fs/launch", path="/data/test/payload-src/hello.elf")
time.sleep(0.5)
check(s == 200 and lines("received.log") == before + 1, f"Files still launches an .elf ({s} {j})")
switch("packages", 0)
check(call("/api/fs/pkg/info", path=pkg)[0] == 200, "Files still opens a .pkg")
switch("packages", 1)
switch("payloads", 1)

# ---- autoload: not at start while Payloads is off, and its list stays
cfg = {"enabled": True, "entries": [{"name": "hello.elf", "delay_ms": 0}]}
fake("boottime", "1797999000 0\n")
call("/api/payloads/autoload/save", post=True, body=json.dumps(cfg).encode())
switch("payloads", 0)
before = lines("received.log")
start()
time.sleep(5)
check(lines("received.log") == before, "autoload sends nothing while Payloads is off")
check(switch("payloads", 1)[0] == 200, "Payloads on again")
j = call("/api/payloads/autoload")[1]
check(j["config"]["enabled"] and len(j["config"]["entries"]) == 1 and j["run"]["state"] == "idle", "the autoload list is kept")
start()
s, j = switch("payloads", 0)
check(s == 409 and "Autoload" in j["error"], "refused during the autoload countdown")
call("/api/payloads/autoload/cancel", post=True)
time.sleep(0.5)
cfg["enabled"] = False
call("/api/payloads/autoload/save", post=True, body=json.dumps(cfg).encode())

# ---- Temperature and fan
for name in ("fan.bin", "fan_fail", "fan_other"):
    fake(name)
switch("fan", 0)
start()
reads = lines("sensor_reads.log")
j = call("/api/settings/system")[1]
check(not j["fan"]["on"] and j["temps"] == {"cpu": -1, "gpu": -1} and j["fan"]["duty_pct"] == -1 and j["fan"]["target"] == 0,
      "off: no values")
check(lines("sensor_reads.log") == reads, "off: no sensor is read")
switch("fan", 1)
check(call("/api/settings/fan", post=True, target=70, enabled=1, apply_at_start=1)[0] == 200, "fan target set")
check(switch("fan", 0)[0] == 200, "off while BFpilot controls the fan")
saved = json.load(open(os.path.join(DATA, "fan.json")))
check(saved["enabled"] is False and saved["target"] == 70, "fan control ended, the chosen target is remembered")
time.sleep(3)
check(open(os.path.join(FAKE, "fan.bin"), "rb").read()[5] == 91, "the console's own value is back and stays")
start()
check(open(os.path.join(FAKE, "fan.bin"), "rb").read()[5] == 91, "and is not changed at the next start")
switch("fan", 1)
call("/api/settings/fan", post=True, target=70, enabled=1)
fake("fan_fail", "1")
s, j = switch("fan", 0)
check(s == 502 and call("/api/settings/prefs")[1]["fan"], "stays on when the fan value cannot be put back")
fake("fan_fail")
fake("fan_other", "80")
s, j = switch("fan", 0)
fake("fan_other")
check(s == 200 and open(os.path.join(FAKE, "fan.bin"), "rb").read()[5] == 70, "a value another tool set is left alone")
fake("fan.bin")
switch("fan", 1)

# ---- embedded files: the copy on disk
helpers = os.path.join(DATA, "helpers.bin")
check(os.stat(helpers).st_mode & 0o777 == 0o600 and os.path.getsize(helpers) > 50000, "copy written for BFpilot only")
os.unlink(helpers)
os.symlink("/etc/passwd", helpers)
start()
check(not os.path.islink(helpers), "a link in its place is not followed")
os.unlink(helpers)
os.mkdir(helpers)
start()
check(call("/api/status")[0] == 200, "starts when the copy cannot be written")
os.rmdir(helpers)
start()

# ---- idle connections close by themselves; a used one stays open
idle = socket.create_connection(("127.0.0.1", 5905))
used = socket.create_connection(("127.0.0.1", 5905))
started = time.monotonic()
idle.settimeout(25)
used.settimeout(5)
ok = True
closed = False
while time.monotonic() - started < 20:
    used.sendall(b"GET /api/settings/prefs HTTP/1.1\r\nHost: x\r\n\r\n")
    # TCP can split a response between header and body. Consume both before
    # sending the next request, and observe the idle socket as it closes.
    with http.client.HTTPResponse(used) as reply:
        reply.begin()
        reply.read()
        ok = ok and reply.status == 200 and not reply.will_close
    if select.select([idle], [], [], 1)[0]:
        closed = idle.recv(1) == b""
        break
waited = time.monotonic() - started
idle.close()
used.close()
check(closed and 14 <= waited <= 18, f"idle socket closes after 15 seconds ({waited:.3f}s)")
check(ok, "all responses on the active socket were complete and successful")
slow = socket.create_connection(("127.0.0.1", 5905))
slow.settimeout(30)
slow.sendall(b"GET /api/settings/prefs HTTP/1.1\r\n")
time.sleep(17)
slow.sendall(b"Host: x\r\n\r\n")
check(slow.recv(4096).startswith(b"HTTP/1.1 200"), "a slow request is not cut off")

for n in NAMES:
    switch(n, 1)
stop()
loader.kill()
print("failures=%d" % len(failures))
sys.exit(1 if failures else 0)
