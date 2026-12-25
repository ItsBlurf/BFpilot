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
check("Other Drive.pkg" not in pk, "a file from another drive is not followed")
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
for bad, code in (("relative", 400), ("/data/test/nope", 404), ("/data/test/mypkgs", 409),
                  ("/data//test/mypkgs", 409), ("/data/test/./mypkgs/", 409), ("/data/../etc", 400)):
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

# ---- an idle index leaves memory and comes back unchanged (test builds: 4 s)
q = lambda: [x["path"] for x in call("/api/fs/search", action=None, q="clip", limit=20)[1].get("results", [])]
first = q()
_, before = call("/api/fs/search/status", action=None)
time.sleep(7)
logs = call("/api/diag/logs", action=None, tail=200, fmt="text")[1].decode()
check("released the idle index" in logs, "idle search index is released")
_, after = call("/api/fs/search/status", action=None)
check(after["indexed"] and all(after[k] == before[k] for k in ("entries", "files", "dirs", "builtAt", "root", "stale")),
      "status is the same without the index in memory")
check(first and q() == first, "search works again after the release")
time.sleep(7)
s, j = call("/api/storage/largest", root="/data", kind="files", limit=3)
check(s == 200 and len(j["results"]) == 3, "biggest files work after the release")
# A saved index that was damaged meanwhile is refused, not read past its end.
import glob
idx = [p for p in glob.glob(os.path.join(FIX, "data/BFpilot/*")) if os.path.isfile(p) and open(p, "rb").read(11) == b"BFPILOT_IDX"][0]
good = open(idx, "rb").read()
time.sleep(7)
bad = bytearray(good); head = 12 + 4 + 8 * 9 + 1024 + 8
bad[head:head + 4] = b"\xff\xff\xff\x7f"
open(idx, "wb").write(bytes(bad))
s, _ = call("/api/fs/search", action=None, q="clip")
check(s == 409, "damaged saved index is refused")
open(idx, "wb").write(good)
check(q() == first, "and the repaired one is used again")

# ---- pages are stored as gzip and unpacked for clients without it
import gzip
for page in ("/files.html", "/sections.js"):
    plain = urllib.request.urlopen(BASE + page, timeout=20)
    body = plain.read()
    packed = urllib.request.urlopen(urllib.request.Request(BASE + page, headers={"Accept-Encoding": "gzip"}), timeout=20)
    check(plain.headers.get("Content-Encoding") is None and packed.headers.get("Content-Encoding") == "gzip"
          and gzip.decompress(packed.read()) == body and len(body) > 20000, f"{page} served both ways")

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
check(j["temps"] == {"cpu": 55, "gpu": 57}, "CPU and GPU temperatures read")
fake("soc", 3)
check(call("/api/settings/system")[1]["temps"] == {"cpu": 55, "gpu": -1}, "a missing GPU sensor is reported as unknown")
fake("soc", 8)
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
writes_before_conflict = len(fan_writes())
fake("fan_other", 80)
time.sleep(8.5)
_, j = call("/api/settings/system")
check(j["fan"]["guard"] == "conflict", "conflict detected and guard stopped")
n = len(fan_writes())
check(n == writes_before_conflict, "no writes even on the first conflicting fan reading")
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

# ---- what could not be saved is said, and a refused target is not remembered
FAN_JSON = os.path.join(FIX, "data/BFpilot/fan.json")
fan_saved = lambda: json.load(open(FAN_JSON))
s, _ = call("/api/settings/fan", post=True, target=72)
check(s == 200 and fan_saved()["target"] == 72, "accepted target is saved")
fake("fan_fail", 1)
s, _ = call("/api/settings/fan", post=True, target=66)
check(s >= 500 and fan_saved()["target"] == 72, "a target the console refused is not saved")
fake("fan_fail", None)
os.mkdir(FAN_JSON + ".tmp")  # every save fails, reading still works
s, j = call("/api/settings/fan", post=True, target=74)
check(s == 500 and "could not be saved" in j["error"], "set but not saved is reported")
s, j = call("/api/settings/fan/restore", post=True)
check(s == 500 and "could not be saved" in j["error"], "restore reports a failed save")
_, j = call("/api/settings/system")
check(j["fan"]["target"] == 91, "the default target is back anyway")
s, j = call("/api/settings/fan", post=True, enabled=0)
check(s == 500 and "could not be saved" in j["error"], "turning off reports a failed save")
os.rmdir(FAN_JSON + ".tmp")
s, _ = call("/api/settings/fan/restore", post=True)
check(s == 200 and fan_saved()["enabled"] is False, "works again once saving works")

# ---- uploads and renames never replace a file that was not asked about
def upload(name, data, headers=None, **args):
    url = BASE + "/api/fs/upload?" + urllib.parse.urlencode({"path": "/data/keep", "filename": name, **args})
    req = urllib.request.Request(url, data=data, method="POST", headers=headers or {})
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, json.loads(r.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


KEEP = os.path.join(FIX, "data/keep")
read = lambda name: open(os.path.join(KEEP, name), "rb").read()
s, _ = upload("save.dat", b"first")
check(s == 200 and read("save.dat") == b"first", "new file uploads")
s, j = upload("save.dat", b"second")
check(s == 409 and j["error"] == "destination already exists" and read("save.dat") == b"first",
      "an existing file is not replaced without asking")
s, _ = upload("save.dat", b"second", overwrite=1)
check(s == 200 and read("save.dat") == b"second", "a confirmed replacement works")
os.makedirs(os.path.join(KEEP, "folder"), exist_ok=True)
s, _ = upload("folder", b"x", overwrite=1)
check(s == 409 and os.path.isdir(os.path.join(KEEP, "folder")), "a file never replaces a folder")
body = urllib.parse.urlencode([("path", "/data/keep/new one&.dat"), ("path", "/data/keep/save.dat"),
                               ("path", "/data/keep/folder"), ("path", "/data/none/x")]).encode()
with urllib.request.urlopen(BASE + "/api/fs/upload/check", data=body, timeout=10) as r:
    j = json.loads(r.read())
check([(x["index"], x["file"]) for x in j["existing"]] == [(1, True), (2, False)] and
      all(x["stamp"] for x in j["existing"]), f"upload check lists and identifies existing entries ({j})")
s, _ = upload("other.dat", b"other")
s, j = call("/api/fs/rename", src="/data/keep/other.dat", dst="/data/keep/save.dat")
check(s == 409 and read("save.dat") == b"second" and read("other.dat") == b"other",
      "rename does not replace another file")
s, _ = call("/api/fs/rename", src="/data/keep/other.dat", dst="/data/keep/Other.dat")
check(s == 200 and read("Other.dat") == b"other", "rename can change upper and lower case")

# ---- a fast sender fills the first read with headers and body together
import socket
for size in (65536 - 200, 65536, 300000):
    data = os.urandom(size)
    c = socket.create_connection(("127.0.0.1", 5905))
    c.sendall(b"POST /api/fs/upload?path=/data/keep&filename=burst.bin&overwrite=1 HTTP/1.1\r\nHost: x\r\n"
              b"Connection: close\r\nContent-Length: %d\r\n\r\n" % size + data)
    reply = b""
    while chunk := c.recv(4096):
        reply += chunk
    c.close()
    check(b" 200 " in reply.split(b"\r\n")[0] and read("burst.bin") == data, f"upload of {size} bytes in one burst")

# ---- a page from another website cannot command BFpilot
for label, headers, want in (
        ("cross-site page", {"Sec-Fetch-Site": "cross-site"}, 403),
        ("foreign origin", {"Origin": "http://example.com"}, 403),
        ("sandboxed page", {"Origin": "null"}, 403),
        ("foreign referer", {"Referer": "http://example.com/a"}, 403),
        ("own origin", {"Origin": BASE}, 200),
        ("own referer", {"Referer": BASE + "/"}, 200),
        ("own page", {"Sec-Fetch-Site": "same-origin"}, 200)):
    s, _ = upload("save.dat", b"third", headers=headers, overwrite=1)
    check(s == want, f"{label} gets {want}")

def raw(data):
    c = socket.create_connection(("127.0.0.1", 5905), timeout=10)
    c.sendall(data)
    reply = b""
    try:
        while chunk := c.recv(4096):
            reply += chunk
    except OSError:
        pass
    c.close()
    return reply


# ---- a request hidden in the body of another one is never carried out
hidden = b"GET /api/fs/mkdir?path=/data/keep/hidden HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n"
for label, first, want in (
        ("foreign page, page path", b"POST / HTTP/1.1\r\nHost: 127.0.0.1:5905\r\nOrigin: http://example.com\r\n", 403),
        ("foreign page, unknown path", b"POST /x HTTP/1.1\r\nHost: 127.0.0.1:5905\r\nSec-Fetch-Site: cross-site\r\n", 403),
        ("unknown path", b"POST /x HTTP/1.1\r\nHost: 127.0.0.1:5905\r\n", 404),
        ("other method", b"PUT /x HTTP/1.1\r\nHost: 127.0.0.1:5905\r\n", 405),
        ("command that reads no body", b"POST /api/diag/logs HTTP/1.1\r\nHost: 127.0.0.1:5905\r\n", None)):
    for size in (0, 70000):
        body = b"x" * size + hidden
        reply = raw(first + b"Content-Length: %d\r\n\r\n" % len(body) + body)
        got = int(reply.split()[1]) if reply.startswith(b"HTTP/1.1 ") else 0
        check((want is None or got == want) and reply.count(b"HTTP/1.1 ") == 1 and
              not os.path.exists(os.path.join(KEEP, "hidden")), f"hidden request after {label}, {size} bytes ahead ({got})")
# The same two requests one after the other are fine.
reply = raw(b"POST /x HTTP/1.1\r\nHost: 127.0.0.1:5905\r\nContent-Length: 3\r\n\r\nabc"
            b"GET /api/version HTTP/1.1\r\nHost: 127.0.0.1:5905\r\nConnection: close\r\n\r\n")
check(reply.count(b"HTTP/1.1 ") == 2 and b" 200 " in reply, "the connection stays usable after a refused command")
for label, framing in (("chunked body", b"Transfer-Encoding: chunked\r\n"), ("negative length", b"Content-Length: -5\r\n"),
                       ("two lengths in one", b"Content-Length: 3, 3\r\n"),
                       ("two length lines", b"Content-Length: 0\r\nContent-Length: 0\r\n")):
    reply = raw(b"POST /x HTTP/1.1\r\nHost: 127.0.0.1:5905\r\n" + framing + b"\r\n" + hidden)
    check(b" 400 " in reply.split(b"\r\n")[0] and reply.count(b"HTTP/1.1 ") == 1, f"{label} is refused")

# ---- a website's name that points at the console is not BFpilot's page
AGENT = b"User-Agent: Mozilla/5.0\r\n"
for host, agent, want in (
        (b"evil.example.com:5905", AGENT, 403), (b"evil.example.com", b"Accept-Language: en\r\n", 403),
        (b"192.168.1.52.example.com:5905", AGENT, 403), (b"192.168.1.52:5905", AGENT, 200), (b"localhost:5905", AGENT, 200),
        (b"ps5:5905", AGENT, 200), (b"ps5.local:5905", AGENT, 200), (b"PS5.Fritz.Box:5905", AGENT, 403),
        (b"ps5.home.arpa.:5905", AGENT, 200), (b"[fe80::1]:5905", AGENT, 200), (b"ps5.example.com", b"User-Agent: curl/8\r\n", 200)):
    reply = raw(b"GET /api/version HTTP/1.1\r\nHost: " + host + b"\r\n" + agent + b"Connection: close\r\n\r\n")
    got = int(reply.split()[1]) if reply else 0
    check(got == want, f"host {host.decode()} gets {want} (got {got})")

# ---- commands by plain GET: a browser must show that BFpilot's page sent them
MOZ = {"User-Agent": "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36"}
for label, headers, want in (
        ("hidden image request", MOZ, 403),
        ("BFpilot's own page", dict(MOZ, **{"X-BFpilot-Action": "page"}), 200),
        ("own page by referer", dict(MOZ, Referer=BASE + "/"), 200),
        ("a script", {"User-Agent": "curl/8.5.0"}, 200)):
    folder = "/data/keep/get-" + label.replace(" ", "-").replace("'", "")
    request = urllib.request.Request(BASE + "/api/fs/mkdir?path=" + urllib.parse.quote(folder), headers=headers)
    try:
        got = urllib.request.urlopen(request, timeout=10).status
    except urllib.error.HTTPError as e:
        got = e.code
    check(got == want, f"folder creation by GET from {label} gets {want} (got {got})")
for spelling in ("/data", "/data/", "//data", "/./data", "/data/.", "/user//", "/"):
    for route, body in (("/api/fs/delete", {"path": spelling, "recursive": "1"}),
                        ("/api/fs/batch", {"verb": "delete", "path": spelling})):
        try:
            got = urllib.request.urlopen(BASE + route, urllib.parse.urlencode(body).encode(), timeout=10).status
        except urllib.error.HTTPError as e:
            got = e.code
        check(got >= 400, f"{route} refuses {spelling} ({got})")
        if got < 400:
            sys.exit(1)

# A full connection is closed with notice, so the next request never fails.
import http.client
conn, served, announced = http.client.HTTPConnection("127.0.0.1", 5905, timeout=10), 0, 0
try:
    for _ in range(200):
        conn.request("GET", "/api/version")
        reply = conn.getresponse()
        reply.read()
        served += reply.status == 200
        announced += reply.getheader("Connection") == "close"
except (OSError, http.client.HTTPException) as e:
    print("connection ended without notice:", repr(e))
conn.close()
check(served == 200 and announced == 3, f"a full connection says it closes ({served} replies, {announced} notices)")

# ---- the user's settings
def prefs(**change):
    if change:
        return call("/api/settings/prefs", post=True, **change)[0]
    return {k: v for k, v in call("/api/settings/prefs")[1].items() if k != "ok"}


SAVED = os.path.join(FIX, "data/BFpilot/settings.json")
ON = {"packages": True, "payloads": True, "storage": True, "fan": True}
ENABLED = {"notify_jobs": True, "fullscreen": False, "text_size": "normal", "copy_mode": "both", **ON}
DEFAULTS = {**ENABLED, "copy_mode": "paste", **dict.fromkeys(ON, False)}
check(prefs() == ENABLED, "explicit feature choices are loaded")
check(prefs(text_size="xlarge") == 200 and prefs(notify_jobs=0) == 200 and prefs(fullscreen=1) == 200, "settings are saved one at a time")
check(prefs() == {"notify_jobs": False, "fullscreen": True, "text_size": "xlarge", "copy_mode": "both", **ON}, "one setting does not undo the other")
check([prefs(text_size="huge"), prefs(other=1), prefs(copy_mode="x"), prefs(copy_mode="paste", text_size="huge")] == [400] * 4, "unknown settings are refused")
check(prefs(copy_mode="paste") == 200 and prefs(copy_mode="folder") == 200 and prefs()["copy_mode"] == "folder" and prefs()["text_size"] == "xlarge", "copy and move choice is saved")
check(b"window.BFCopy = 'folder';" in urllib.request.urlopen(BASE + "/features.js").read() and prefs(copy_mode="both") == 200, "the page is told the choice")
check(call("/api/settings/prefs", post=True, action="", text_size="normal")[0] == 403, "settings need the action header")
open(SAVED, "w").write("{broken")
check(prefs() == DEFAULTS, "a damaged settings file means the defaults")
with open(SAVED, "w") as settings:
    json.dump(ENABLED, settings)


# ---- PS5 notifications for long jobs
def notes():
    p = os.path.join(FAKE, "notify.log")
    return open(p).read().splitlines() if os.path.exists(p) else []


def run_job(route, body):
    r = urllib.request.Request(BASE + route, data=urllib.parse.urlencode(body).encode())
    with urllib.request.urlopen(r, timeout=60) as x:
        x.read()
    while call("/api/fs/job/status")[1]["busy"]:
        time.sleep(.05)
    time.sleep(.2)


os.makedirs(os.path.join(FIX, "data/note/to"), exist_ok=True)
for n in "abc":
    open(os.path.join(FIX, f"data/note/{n}.txt"), "w").write(n)
before = notes()
run_job("/api/fs/copy", {"src": "/data/note/a.txt", "dst": "/data/note/to", "overwrite": "0"})
check(notes() == before, "a short copy ends quietly")
fake("notify_ms", 0)
run_job("/api/fs/copy", {"src": "/data/note/b.txt", "dst": "/data/note/to", "overwrite": "0"})
check(notes()[len(before):] == ["Copy finished|b.txt"], f"a long copy is reported {notes()[len(before):]}")
before = notes()
run_job("/api/fs/batch", [("verb", "delete"), ("path", "/data/note/to/a.txt"), ("path", "/data/note/to/b.txt")])
check(notes()[len(before):] == ["Delete finished|2 items"], f"several items are one notice {notes()[len(before):]}")
before = notes()
prefs(notify_jobs=0)
run_job("/api/fs/copy", {"src": "/data/note/c.txt", "dst": "/data/note/to", "overwrite": "0"})
check(notes() == before and os.path.exists(os.path.join(FIX, "data/note/to/c.txt")), "no notice when turned off")
prefs(notify_jobs=1)
fake("notify_ms")

# ---- console facts and the cache
CACHE = os.path.join(FIX, "data/BFpilot/cache")
os.makedirs(os.path.join(CACHE, "github"), exist_ok=True)
os.makedirs(os.path.join(CACHE, "keep"), exist_ok=True)
outside = os.path.join(FIX, "data/note/outside.txt")
open(outside, "w").write("stay")
open(os.path.join(CACHE, "x.json"), "w").write("x" * 1000)
open(os.path.join(CACHE, "github/y.json"), "w").write("y" * 500)
link = os.path.join(CACHE, "link.json")
if not os.path.islink(link):
    os.symlink(outside, link)
j = call("/api/settings/console")[1]
check(j["firmware"] == "11.60" and j["model"] == "CFI-HOST" and j["cache"] >= 1500 and j["uptime_s"] >= -1 and "ip" in j, f"console facts {j}")
check(call("/api/settings/cache/clear", post=True, action="")[0] == 403, "clearing needs the action header")
check(call("/api/settings/cache/clear", post=True)[0] == 200 and call("/api/settings/console")[1]["cache"] == 0, "cache cleared")
check(open(outside).read() == "stay" and os.path.islink(link) and os.path.isdir(os.path.join(CACHE, "keep")), "links and other folders are left alone")
os.remove(link)
check(call("/api/payloads/library")[0] == 200 and prefs()["notify_jobs"], "payloads and settings stay")

# ---- a long name in another script arrives whole, with its extension
long_name = "長い名前" * 20
for path, saved in ((f"data/{long_name}/x", long_name + ".tar"), (f"data/{long_name}.bin", long_name + ".bin")):
    os.makedirs(os.path.dirname(os.path.join(FIX, path)), exist_ok=True)
    open(os.path.join(FIX, path), "wb").write(b"1")
    wanted = "/data/" + long_name + (".bin" if path.endswith(".bin") else "")
    ready = json.loads(urllib.request.urlopen(BASE + "/api/fs/download/prepare",
                                              urllib.parse.urlencode({"path": wanted}).encode()).read())
    with urllib.request.urlopen(f"{BASE}/api/fs/download?id={ready['id']}") as reply:
        header = reply.headers["Content-Disposition"]
        reply.read()
    check(header.endswith("filename*=UTF-8''" + urllib.parse.quote(saved)), f"download name is complete ({len(header)} characters)")

print(f"\n{len(failures)} failures")
sys.exit(1 if failures else 0)
