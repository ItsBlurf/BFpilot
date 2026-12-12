#!/usr/bin/env python3
"""Host API test for Packages, Storage and Settings (fan/temperatures).

Expects the host server already running on the fixture tree (see
run_extras_suite.sh). Usage: test_api_more.py FIXTURE_ROOT FAKE_DIR
"""
import json
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

FIX, FAKE = sys.argv[1], sys.argv[2]
BASE = "http://127.0.0.1:5905"
failures = []


def check(cond, label):
    print(("ok   " if cond else "FAIL ") + label, flush=True)
    if not cond:
        failures.append(label)


def call(route, post=False, action="extras", **args):
    url = BASE + route + ("?" + urllib.parse.urlencode(args) if args else "")
    req = urllib.request.Request(url, data=b"" if post else None, method="POST" if post else "GET")
    if action:
        req.add_header("X-BFpilot-Action", action)
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            raw = r.read()
            ctype = r.headers.get("Content-Type", "")
            return r.status, (json.loads(raw or b"{}") if "json" in ctype else raw)
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def fake(name, value=None):
    p = os.path.join(FAKE, name)
    if value is None:
        if os.path.exists(p):
            os.remove(p)
    else:
        open(p, "w").write(str(value))


def fan_writes():
    p = os.path.join(FAKE, "fan_writes.log")
    return open(p).read().splitlines() if os.path.exists(p) else []


# ---------------------------------------------------------------- Packages
s, j = call("/api/packages/list")
end = time.time() + 30
while j.get("scanning") and time.time() < end:
    time.sleep(0.2)
    s, j = call("/api/packages/list")
pk = {os.path.basename(p["path"]): p for p in j.get("packages", [])}
check(s == 200 and not j["scanning"] and j["scanned_at"] > 0, "package scan finished")
check(pk.get("Fixture Racer v0.9.pkg", {}).get("state") == "newer", "older PKG than installed -> 'newer installed'")
check(pk.get("Fixture Puzzle.pkg", {}).get("state") == "same", "same version detected")
check(pk.get("Fixture Shooter 1.10.pkg", {}).get("state") == "older", "update available on ext drive title")
check(pk.get("Fixture New Game.pkg", {}).get("state") == "not_installed", "not installed")
check("Fixture Data Game.pkg" in pk, "/data/pkg scanned")
check("Too Deep.pkg" not in pk, "depth limit respected")
racer = pk.get("Fixture Racer v0.9.pkg", {})
check(racer.get("title") == "Fixture Racer" and racer.get("title_id") == "PPSA00001"
      and racer.get("installed_version") == "01.000.000" and racer.get("has_icon"), "package details")
# A symlink and a user folder.
os.makedirs(os.path.join(FIX, "data/test/mypkgs/sub"), exist_ok=True)
os.makedirs(os.path.join(FIX, "data/test/elsewhere"), exist_ok=True)
import shutil
shutil.copy(os.path.join(FIX, "data/pkg/Fixture Data Game.pkg"), os.path.join(FIX, "data/test/mypkgs/sub/Copy.pkg"))
shutil.copy(os.path.join(FIX, "data/pkg/Fixture Data Game.pkg"), os.path.join(FIX, "data/test/elsewhere/Linked.pkg"))
os.symlink("/data/test/elsewhere", os.path.join(FIX, "data/test/mypkgs/link"))
s, j = call("/api/packages/folders/add", post=True, path="/data/test/mypkgs/")
check(s == 200 and j["folders"] == ["/data/test/mypkgs"], "folder added (trailing slash trimmed)")
for bad, code in (("relative", 400), ("/data/test/nope", 404), ("/data/test/mypkgs", 409), ("/data/../etc", 400)):
    s, _ = call("/api/packages/folders/add", post=True, path=bad)
    check(s == code, f"folder add {bad!r} -> {code}")
s, _ = call("/api/packages/folders/add", path="/data/test")
check(s in (403, 404), "folder add over GET refused")
s, j = call("/api/packages/list", refresh=1)
while j.get("scanning"):
    time.sleep(0.2)
    _, j = call("/api/packages/list")
names = {os.path.basename(p["path"]) for p in j["packages"]}
check("Copy.pkg" in names and "Linked.pkg" not in names, "user folder scanned, symlinks not followed")
s, j = call("/api/packages/folders/remove", post=True, path="/data/test/mypkgs")
check(s == 200 and j["folders"] == [], "folder removed")
# Installed games' own app.pkg files never appear, even when indexed.
shutil.copy(os.path.join(FIX, "data/pkg/Fixture Data Game.pkg"), os.path.join(FIX, "user/app/PPSA00001/app.pkg"))
s, j = call("/api/fs/search/rebuild", action=None, root="/user")
check(s == 200, "index of /user started")
end = time.time() + 30
while time.time() < end:
    time.sleep(0.3)
    _, st = call("/api/fs/search/status", action=None)
    if not st.get("running"):
        break
s, j = call("/api/packages/list", refresh=1)
while j.get("scanning"):
    time.sleep(0.2)
    _, j = call("/api/packages/list")
check(not any(p["path"].startswith("/user/") for p in j["packages"]), "installed app.pkg files not listed")
# PKGs from an index already in memory are listed too (elsewhere/ is in no scan root).
s, j = call("/api/fs/search/rebuild", action=None, root="/data/test")
check(s == 200, "index build started")
end = time.time() + 30
while time.time() < end:
    time.sleep(0.3)
    _, st = call("/api/fs/search/status", action=None)
    if not st.get("running"):
        break
s, j = call("/api/packages/list", refresh=1)
while j.get("scanning"):
    time.sleep(0.2)
    _, j = call("/api/packages/list")
names = {os.path.basename(p["path"]) for p in j["packages"]}
check("Linked.pkg" in names and "Copy.pkg" in names, "indexed packages listed")
check(sum(1 for p in j["packages"] if p["path"].endswith("/Fixture Data Game.pkg")) == 1, "no duplicate from index")

# ---------------------------------------------------------------- Storage
s, j = call("/api/storage/titles")
t = {(x["kind"], x["id"], x["label"]): x for x in j.get("titles", [])}
check(s == 200 and ("app", "PPSA00001", "") in t and ("patch", "PPSA00001", "") in t
      and ("addcont", "PPSA00001", "SKINPACK0001") in t and ("app", "PPSA00003", "") in t, "installed titles listed")
check(t[("app", "PPSA00001", "")]["name"] == "Fixture Racer" and t[("app", "PPSA00003", "")]["base"] == "/mnt/ext1/user",
      "names and storage location")
hb, ps4 = t.get(("app", "HBRW00001", ""), {}), t.get(("app", "CUSA00001", ""), {})
check(hb.get("name") == "Fixture Homebrew" and hb.get("version") == "01.000.000" and hb.get("icon"),
      "homebrew tile metadata from its app folder")
check(ps4.get("name") == "Fixture PS4 Game" and ps4.get("version") == "01.05" and ps4.get("icon"),
      "PS4 title metadata from param.sfo")
for tid in ("HBRW00001", "CUSA00001"):
    s, icon = call("/api/storage/icon", id=tid)
    check(s == 200 and icon[:4] == b"\x89PNG", f"{tid} icon served")
s, icon = call("/api/storage/icon", id="PPSA00001")
check(s == 200 and icon[:4] == b"\x89PNG", "title icon served")
s, _ = call("/api/storage/icon", id="../../x")
check(s == 400, "icon rejects invalid ids")
for args, code in (({"kind": "app", "id": "ppsa00001"}, 400), ({"kind": "app", "id": "PPSA0001"}, 400),
                   ({"kind": "addcont", "id": "PPSA00001", "label": "../x"}, 400),
                   ({"kind": "rm", "id": "PPSA00001"}, 400), ({"kind": "app", "id": "PPSA00099"}, 404)):
    s, _ = call("/api/storage/uninstall", post=True, **args)
    check(s == code, f"uninstall {args} -> {code}")
s, _ = call("/api/storage/uninstall", post=True, action="", kind="app", id="PPSA00002")
check(s == 403, "uninstall needs the action header")
fake("uninstall", "80990015")
s, j = call("/api/storage/uninstall", post=True, kind="app", id="PPSA00002")
check(s == 409 and "Nothing was deleted" in j.get("error", "") and j["sony_rc"] == 0x80990015, "console refusal reported")
check(os.path.isdir(os.path.join(FIX, "user/app/PPSA00002")), "refused uninstall leaves the folder")
fake("uninstall", None)
s, j = call("/api/storage/uninstall", post=True, kind="addcont", id="PPSA00001", label="SKINPACK0001")
check(s == 200 and j["ok"], "add-on uninstall accepted")
gone = False
for _ in range(30):
    _, j = call("/api/storage/exists", kind="addcont", id="PPSA00001", label="SKINPACK0001")
    if not j["exists"]:
        gone = True
        break
    time.sleep(0.2)
check(gone and os.path.isdir(os.path.join(FIX, "user/addcont/PPSA00001/MAPPACK00002")), "only that add-on removed")
log = open(os.path.join(FAKE, "uninstall.log")).read()
check("3 PPSA00001 SKINPACK0001" in log and "PPSA00099" not in log, "worker asked only for valid targets")

# Largest (needs the index): build it, then query.
s, j = call("/api/fs/search/rebuild", action="", root="/data")
check(s == 200, "index rebuild started")
for _ in range(150):
    time.sleep(0.2)
    _, st = call("/api/fs/search/status")
    if isinstance(st, dict) and not st.get("running") and st.get("builtAt"):
        break
s, j = call("/api/storage/largest", root="/data", kind="files", limit=3)
res = [r["path"] for r in j.get("results", [])]
check(s == 200 and res[:3] == ["/data/test/big/videos/clip0.mp4", "/data/test/big/videos/clip1.mp4",
                               "/data/test/big/videos/clip2.mp4"], f"largest files {res}")
s, j = call("/api/storage/largest", root="/data", kind="folders", limit=5)
fold = {r["path"]: r["size"] for r in j.get("results", [])}
check(fold.get("/data/test/big/videos") == 470 << 20 and fold.get("/data/test/big") == 470 << 20
      and fold.get("/data/test", 0) >= 470 << 20, "folder sizes summed")
check("/data" not in fold, "root itself not listed")
s, j = call("/api/storage/largest", root="/data", kind="files", type="pkg")
check(s == 200 and all(r["path"].endswith(".pkg") for r in j["results"]) and j["results"], "type filter")

# ---------------------------------------------------------------- Settings / fan
title_parent = os.path.join(FIX, "user/app")
os.rename(title_parent, title_parent + "-held")
os.symlink("app", title_parent)
try:
    s, j = call("/api/storage/exists", kind="app", id="CUSA00001")
    check(s == 503 and "exists" not in j, "title lookup error does not report removal")
finally:
    os.unlink(title_parent)
    os.rename(title_parent + "-held", title_parent)

fake("fan_stock", 95)
s, _ = call("/api/settings/fan", post=True, target=92)
check(s == 503 and not fan_writes(), "implausible stock cannot authorize a target above 91")
fake("fan_stock")
s, j = call("/api/settings/system")
f = j.get("fan", {})
check(s == 200 and f["supported"] and f["target"] == 91 and f["stock"] == 91 and f["guard"] == "off", "fan read")
check(j["temps"]["cpu"] == 55 and j["temps"]["soc"] == [50, 51, 52], "temperatures read")
check(f["duty_pct"] == 29, "duty as percent")
check(fan_writes() == [], "reading never writes")
st = json.load(open(os.path.join(FIX, "data/BFpilot/fan-state.json")))
check(st["stock"] == 91 and st["boot_sec"] == 1797000000, "stock recorded for this boot")
for bad in (49, 92, 120):
    s, _ = call("/api/settings/fan", post=True, target=bad)
    check(s == 400, f"target {bad} refused")
s, _ = call("/api/settings/fan", post=True, action="", target=70)
check(s == 403, "fan write needs the action header")
check(fan_writes() == [], "refused requests wrote nothing")
before = open(os.path.join(FAKE, "fan.bin"), "rb").read() if os.path.exists(os.path.join(FAKE, "fan.bin")) else None
s, j = call("/api/settings/fan", post=True, target=75)
check(s == 200, "target 75 applied")
w = fan_writes()
check(len(w) == 1 and int(w[0][10:12], 16) == 75, "one write with byte 5 = 75")
obj = bytes.fromhex(w[0])
ref = bytes([0, 0, 0] + [0x10 + i for i in range(3, 28)])
check(obj[:5] == ref[:5] and obj[6:] == ref[6:], "only byte 5 changed")
_, j = call("/api/settings/system")
check(j["fan"]["target"] == 75 and j["fan"]["guard"] == "guarding", "readback and guard on")
# The system resets to stock (game/home switch): guard re-applies.
obj = bytearray(open(os.path.join(FAKE, "fan.bin"), "rb").read()); obj[5] = 91
open(os.path.join(FAKE, "fan.bin"), "wb").write(bytes(obj))
time.sleep(4.5)
_, j = call("/api/settings/system")
check(j["fan"]["target"] == 75 and j["fan"]["reapplied"] >= 1, "guard re-applied after a stock reset")
# Another tool keeps writing 80: stop after 3 polls and notify.
fake("fan_other", 80)
time.sleep(8.5)
_, j = call("/api/settings/system")
check(j["fan"]["guard"] == "conflict", "conflict detected and guard stopped")
n = len(fan_writes())
time.sleep(2.5)
check(len(fan_writes()) == n, "no writes after the conflict")
fake("fan_other", None)
s, j = call("/api/settings/fan/restore", post=True)
check(s == 200 and "91" in j["message"], "restore stock")
_, j = call("/api/settings/system")
check(j["fan"]["target"] == 91 and not j["fan"]["enabled"] and j["fan"]["guard"] == "off", "stock back, control off")
# Device failures stop writing.
call("/api/settings/fan", post=True, target=70)
fake("fan_fail", 1)
time.sleep(7.5)
_, j = call("/api/settings/system")
check(j["fan"]["guard"] == "failed" and not j["fan"]["supported"], "device failure stops the guard")
fake("fan_fail", None)
call("/api/settings/fan/restore", post=True)
s, j = call("/api/settings/fan", post=True, enabled=0)
check(s == 200, "fan control off")
cfg = json.load(open(os.path.join(FIX, "data/BFpilot/fan.json")))
check(cfg["enabled"] is False and cfg["target"] == 70, "setting saved off (target kept)")

print(f"\n{len(failures)} failures")
sys.exit(1 if failures else 0)
