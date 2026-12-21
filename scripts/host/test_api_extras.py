#!/usr/bin/env python3
"""Host API test for the 0.5.0 extras (Payloads, GitHub, catalog, Running).

Runs against the host server started by scripts/host/run_extras_suite.sh, with
the TLS fixture standing in for GitHub/catalog hosts and fake_elfldr standing
in for the loader. Usage: test_api_extras.py FIXTURE_ROOT FAKE_DIR TLS_WORK
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
import ssl
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

FIX, FAKE, TLS = sys.argv[1], sys.argv[2], sys.argv[3]
BASE = "http://127.0.0.1:5905"
LIB = os.path.join(FIX, "data/BFpilot/payloads")
SHA = json.load(open(os.path.join(TLS, "payloads.json")))["sha256"]
PICTURES = {k: __import__("base64").b64decode(v) for k, v in json.load(open(os.path.join(TLS, "payloads.json")))["pictures"].items()}
ICONS = os.path.join(FIX, "data/BFpilot/cache/github")
failures = []


def check(cond, label):
    print(("ok   " if cond else "FAIL ") + label, flush=True)
    if not cond:
        failures.append(label)


def call(route, post=False, action="extras", body=None, **args):
    if route == "/api/system/processes/stop" and "identity" not in args:
        _, snapshot = call("/api/system/processes", system=1)
        args["identity"] = next((p["identity"] for p in snapshot["processes"] if p["pid"] == args["pid"]), "")
    url = BASE + route + ("?" + urllib.parse.urlencode(args) if args else "")
    req = urllib.request.Request(url, data=(body if body is not None else (b"" if post else None)),
                                 method="POST" if post else "GET")
    if action:
        req.add_header("X-BFpilot-Action", action)
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        raw = e.read()
        try:
            return e.code, json.loads(raw or b"{}")
        except ValueError:
            return e.code, {"raw": raw[:200].decode("latin-1")}


def fixture_mode(**mode):
    # Verified against the fixture's own test CA; the address has no hostname.
    ctx = ssl.create_default_context(cafile=os.path.join(TLS, "ca.pem"))
    ctx.check_hostname = False
    q = urllib.parse.urlencode(mode)
    urllib.request.urlopen(f"https://127.0.0.1:18443/_mode?{q}", context=ctx, timeout=10).read()


def fixture_hits():
    ctx = ssl.create_default_context(cafile=os.path.join(TLS, "ca.pem"))
    ctx.check_hostname = False
    raw = urllib.request.urlopen("https://127.0.0.1:18443/_state", context=ctx, timeout=10).read()
    return {k: v for k, v in json.loads(raw)["hits"].items() if not k.endswith("/_state")}


def picture(route, **args):
    """(status, content type, bytes) of a picture route."""
    url = BASE + route + "?" + urllib.parse.urlencode(args)
    try:
        with urllib.request.urlopen(url, timeout=90) as r:
            return r.status, r.headers.get("Content-Type", ""), r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.headers.get("Content-Type", ""), e.read()


def wait_job(timeout=60):
    end = time.time() + timeout
    while time.time() < end:
        _, j = call("/api/payloads/job")
        if j.get("state") != "running":
            return j
        time.sleep(0.2)
    return {"state": "timeout"}


def sha_file(p):
    return hashlib.sha256(open(p, "rb").read()).hexdigest()


def received():
    p = os.path.join(FAKE, "received.log")
    return open(p).read().split("\n")[:-1] if os.path.exists(p) else []


# ---- library basics
s, j = call("/api/payloads/library")
check(s == 200 and j["ok"] and j["payloads"] == [] and j["https"] is True, "empty library, HTTPS built in")
check(os.path.isdir(LIB), "library folder created")

s, j = call("/api/payloads/import", post=True, action="", path="/data/test/payload-src/receipt.elf")
check(s == 403, "import without the action header is refused")
s, j = call("/api/payloads/import", path="/data/test/payload-src/receipt.elf")
check(s in (403, 404), "import over GET is refused")
s, j = call("/api/payloads/import", post=True, path="/data/test/payload-src/receipt.elf")
check(s == 200 and j.get("name") == "receipt.elf", "import copies a payload")
src_sha = sha_file(os.path.join(FIX, "data/test/payload-src/receipt.elf"))
check(sha_file(os.path.join(LIB, "receipt.elf")) == src_sha, "imported bytes match the source")
s, j = call("/api/payloads/import", post=True, path="/data/test/payload-src/receipt.elf")
check(s == 409 and j.get("conflict"), "second import reports a name conflict")
s, j = call("/api/payloads/import", post=True, path="/data/test/payload-src/receipt.elf", mode="update")
check(s == 409 and j.get("conflict"), "import cannot use update mode to replace a file")
s, j = call("/api/payloads/import", post=True, path="/data/test/payload-src/receipt.elf", mode="keep")
check(s == 200 and j.get("name") == "receipt (2).elf", "keep both gives a numbered name")
s, j = call("/api/payloads/import", post=True, path="/data/test/payload-src/notes.txt")
check(s == 400, "non-payload file refused")
s, j = call("/api/payloads/import", post=True, path="/data/test/payload-src/missing.elf")
check(s == 404, "missing file reported")
s, j = call("/api/payloads/import", post=True, path="/data/BFpilot/payloads/receipt.elf")
check(s == 409, "importing from the library itself refused")
s, j = call("/api/payloads/favorite", post=True, name="receipt.elf", on=1)
check(s == 200, "favorite on")
s, j = call("/api/payloads/library")
names = {p["name"]: p for p in j["payloads"]}
check(set(names) == {"receipt.elf", "receipt (2).elf"}, "library lists both files")
check(names["receipt.elf"]["favorite"] and names["receipt.elf"]["meta"]["source"] == "import"
      and names["receipt.elf"]["meta"]["sha256"] == src_sha, "favorite and metadata recorded")
for bad in ("../x.elf", ".hidden.elf", "a/b.elf", ""):
    s, _ = call("/api/payloads/delete", post=True, name=bad)
    check(s == 400, f"delete rejects name {bad!r}")
s, j = call("/api/payloads/delete", post=True, name="receipt (2).elf")
check(s == 200 and not os.path.exists(os.path.join(LIB, "receipt (2).elf"))
      and not os.path.exists(os.path.join(LIB, ".meta/receipt (2).elf.json")), "delete removes file and metadata")

s, j = call("/api/payloads/updates", refresh=1)
check(s == 200 and j["checked"] == 0 and j["failed"] == 0, "imports alone have no update sources")
long_name = "a" * 196 + ".elf"
long_src = "/data/test/payload-src/" + long_name
open(FIX + long_src, "wb").write(b"long")
s, j = call("/api/payloads/import", post=True, path=long_src)
check(s == 200 and j.get("name") == long_name, "200-byte name kept intact")
s, j = call("/api/payloads/import", post=True, path=long_src, mode="keep")
check(s == 400 and [x for x in os.listdir(LIB) if x.startswith("aaaa")] == [long_name],
      "no numbered copy if its extension would be truncated")
call("/api/payloads/favorite", post=True, name=long_name, on=1)
check(any(x["name"] == long_name and x["favorite"] for x in call("/api/payloads/library")[1]["payloads"]),
      "long favorite survives reload")
call("/api/payloads/delete", post=True, name=long_name)
os.remove(FIX + long_src)
s, j = call("/api/payloads/import", post=True, path="/data/test/payload-src/a" + long_name)
check(s == 400, "overlong basename rejected before import")

# ---- launch + running
before = len(received())
s, j = call("/api/payloads/launch", post=True, name="receipt.elf")
check(s == 200, "launch sends the payload")
s, _ = call("/api/payloads/launch", post=True, name="receipt.elf")
check(s >= 400 and len(received()) == before + 1, "immediate duplicate launch blocked")
rec = received()
check(len(rec) == before + 1 and rec[-1].split()[2] == src_sha, "loader received the exact bytes")
s, j = call("/api/system/processes")
procs = j.get("processes", [])
mine = [p for p in procs if p["kind"] == "started"]
check(s == 200 and any(p["kind"] == "bfpilot" for p in procs), "process list includes BFpilot itself")
check(len(mine) == 1 and mine[0]["label"] == "receipt.elf" and mine[0]["stoppable"], "launched payload attributed")
proc_table = os.path.join(FAKE, "procs.txt")
with open(proc_table) as f:
    original = f.read()
pid = mine[0]["pid"]
identity = mine[0]["identity"]
other_rows = "".join(line for line in original.splitlines(keepends=True) if line.split()[0] != str(pid))
with open(proc_table, "w") as f:
    f.write(other_rows + f"{pid} 100 0 2048 websrv.elf term 555555\n")
_, snapshot = call("/api/system/processes")
replacement = next(p for p in snapshot["processes"] if p["pid"] == pid)
check(replacement["kind"] == "loader" and not replacement["stoppable"], "reused PID stays protected")
s, _ = call("/api/system/processes/stop", post=True, pid=pid, foreign=1, identity=identity)
check(s == 403, "reused protected PID cannot be stopped")
with open(proc_table, "w") as f:
    f.write(other_rows + f"{pid} 100 0 2048 payload.elf term 555556\n")
s, _ = call("/api/system/processes/stop", post=True, pid=pid, foreign=1, identity=identity)
check(s == 412, "same-name replacement cannot be stopped by a stale request")
with open(proc_table, "w") as f:
    f.write(other_rows + f"{pid} 100 0 2048 payload.elf reuse {pid}\n")
s, _ = call("/api/system/processes/stop", post=True, pid=pid, identity=identity)
check(s == 412, "PID reused after SIGTERM is spared SIGKILL")
with open(proc_table, "w") as f:
    f.write(original)
check(any(p["kind"] == "loader" and not p["stoppable"] for p in procs), "loader shown and protected")
check(any(p["kind"] == "payload" and p["name"] == "payload.elf" for p in procs), "foreign payload shown")
check(not any(p["kind"] == "system" for p in procs), "system processes hidden by default")
_, j2 = call("/api/system/processes", system=1)
check(any(p["kind"] == "system" for p in j2["processes"]), "system processes listed on request")
by_pid = {p["pid"]: p for p in j2["processes"]}
for pid in (1, 55, 57, 75):   # Sony services, several named .elf
    check(by_pid.get(pid, {}).get("kind") == "system" and not by_pid[pid]["stoppable"],
          f"pid {pid} ({by_pid.get(pid, {}).get('name')}) is a protected system process")
check(by_pid.get(86, {}).get("kind") == "payload", "loader-started daemon under pid 1 is a payload")
check(by_pid.get(300, {}).get("kind") == "payload", "payload.elf under elfldr is a payload")
s, _ = call("/api/system/processes/stop", post=True, pid=57, foreign=1)
check(s == 403, "stopping a Sony .elf service refused even with confirmation")
s, _ = call("/api/system/processes/stop", post=True, pid=1, foreign=1)
check(s in (400, 403), "pid 1 refused")
self_pid = j["self"]
s, _ = call("/api/system/processes/stop", post=True, pid=self_pid)
check(s == 403, "stopping BFpilot itself refused")
loader = [p for p in procs if p["kind"] == "loader"][0]
s, _ = call("/api/system/processes/stop", post=True, pid=loader["pid"])
check(s == 403, "stopping the loader refused")
system = [p for p in j2["processes"] if p["name"] == "SceShellUI"][0]
s, _ = call("/api/system/processes/stop", post=True, pid=system["pid"])
check(s == 403, "stopping a system process refused")
foreign = [p for p in procs if p["kind"] == "payload"][0]
s, j = call("/api/system/processes/stop", post=True, pid=foreign["pid"])
check(s == 409, "foreign payload needs a second confirmation")
s, j = call("/api/system/processes/stop", post=True, pid=mine[0]["pid"])
check(s == 200 and j["message"] == "Stopped", "own payload stops with SIGTERM")
s, j = call("/api/system/processes/stop", post=True, pid=mine[0]["pid"])
check(s == 404, "stopped process is gone")
s, j = call("/api/system/processes/stop", post=True, pid=foreign["pid"], foreign=1)
check(s == 200, "foreign payload stops after confirmation")
s, j = call("/api/system/processes/stop", post=True, action="", pid=12345)
check(s == 403, "stop without the action header refused")
# A payload that ignores SIGTERM is forced.
with open(os.path.join(FIX, "data/test/payload-src/stuck.elf"), "wb") as f:
    f.write(b"STUCK" + b"\0" * 64)
call("/api/payloads/import", post=True, path="/data/test/payload-src/stuck.elf")
call("/api/payloads/launch", post=True, name="stuck.elf")
_, j = call("/api/system/processes")
stuck = [p for p in j["processes"] if p["label"] == "stuck.elf"]
check(len(stuck) == 1, "stuck payload attributed")
s, j = call("/api/system/processes/stop", post=True, pid=stuck[0]["pid"])
check(s == 200 and "forced" in j.get("message", ""), "stuck payload is forced to stop")
sig = open(os.path.join(FAKE, "signals.log")).read()
check(f"{stuck[0]['pid']} 15" in sig and f"{stuck[0]['pid']} 9" in sig, "SIGTERM then SIGKILL sent")
signalled = {line.split()[0] for line in sig.splitlines() if line.strip()}
check(not signalled & {str(loader["pid"]), str(system["pid"]), "1", "55", "57", "75"},
      "no signal reached protected processes")

# A payload that renames itself right away is still ours.
def rename_new():
    time.sleep(0.35)
    rows = open(proc_table).read().splitlines(keepends=True)
    last = rows[-1].split()
    last[4] = "nanodns.elf"
    open(proc_table, "w").write("".join(rows[:-1]) + " ".join(last) + "\n")
import threading
t = threading.Thread(target=rename_new)
t.start()
call("/api/payloads/launch", post=True, name="receipt.elf")
t.join()
_, j = call("/api/system/processes")
renamed = [p for p in j["processes"] if p["name"] == "nanodns.elf"]
check(len(renamed) == 1 and renamed[0]["kind"] == "started" and renamed[0]["label"] == "receipt.elf", "renamed payload keeps its label")
call("/api/system/processes/stop", post=True, pid=renamed[0]["pid"])
# BFpilot's own named helpers are recognised and protected.
with open(proc_table, "a") as f:
    f.write("991 100 0 2048 bfpilot-7zip term\n")
_, j = call("/api/system/processes")
check([p["kind"] for p in j["processes"] if p["pid"] == 991] == ["helper"], "archive helper recognised by name")
s, _ = call("/api/system/processes/stop", post=True, pid=991, foreign=1)
check(s == 403, "archive helper cannot be stopped")

# Another tool starting a payload right after ours: neither may be called ours.
def second_launch():
    time.sleep(0.35)
    with open(os.path.join(FAKE, "procs.txt"), "a") as f:
        f.write("990 100 0 2048 payload.elf term\n")
t = threading.Thread(target=second_launch)
t.start()
call("/api/payloads/launch", post=True, name="receipt.elf")
t.join()
_, j = call("/api/system/processes")
check(any(p["pid"] == 990 for p in j["processes"]) and not any(p["kind"] == "started" for p in j["processes"]),
      "two new payloads at once: none is labelled as ours")
for p in j["processes"]:
    if p["kind"] == "payload" and p["pid"] >= 300 and p["name"] == "payload.elf":
        call("/api/system/processes/stop", post=True, pid=p["pid"], foreign=1)

# Replacing a payload whose details cannot be written leaves everything as it was.
OLD = os.path.join(LIB, "receipt.elf")
old_bytes, old_meta = open(OLD, "rb").read(), open(os.path.join(LIB, ".meta/receipt.elf.json")).read()
with open(os.path.join(FIX, "data/test/payload-src/receipt.elf"), "ab") as f:
    f.write(b"newer")
block = os.path.join(LIB, ".meta/receipt.elf.json.new.tmp")
os.mkdir(block)
s, j = call("/api/payloads/import", post=True, path="/data/test/payload-src/receipt.elf", mode="replace")
check(s == 500 and open(OLD, "rb").read() == old_bytes and open(os.path.join(LIB, ".meta/receipt.elf.json")).read() == old_meta,
      "failed details write: old payload and details untouched")
check(not [x for x in os.listdir(LIB) if x.startswith(".part")], "no leftover part file")
os.rmdir(block)
details = os.path.join(LIB, ".meta/receipt.elf.json")
os.rename(details, details + ".saved")
os.mkdir(details)
s, j = call("/api/payloads/import", post=True, path="/data/test/payload-src/receipt.elf", mode="replace")
check(s == 500 and open(OLD, "rb").read() == old_bytes, "unusable metadata destination preserves the original")
os.rmdir(details)
os.rename(details + ".saved", details)
s, j = call("/api/payloads/import", post=True, path="/data/test/payload-src/receipt.elf", mode="replace")
check(s == 200 and open(OLD, "rb").read() == old_bytes + b"newer", "replace works once it can be recorded")
with open(os.path.join(FIX, "data/test/payload-src/receipt.elf"), "wb") as f:
    f.write(old_bytes)
call("/api/payloads/import", post=True, path="/data/test/payload-src/receipt.elf", mode="replace")
# Something that cannot be deleted keeps its details and favorite.
os.mkdir(os.path.join(LIB, "odd.elf"))
open(os.path.join(LIB, ".meta/odd.elf.json"), "w").write("{}")
s, _ = call("/api/payloads/delete", post=True, name="odd.elf")
check(s == 500 and os.path.exists(os.path.join(LIB, ".meta/odd.elf.json")), "failed delete keeps the details")
os.rmdir(os.path.join(LIB, "odd.elf"))
os.remove(os.path.join(LIB, ".meta/odd.elf.json"))

# ---- GitHub repositories
s, j = call("/api/payloads/github/repos")
check(s == 200 and j["repos"] == ["ItsBlurf/PoorDS4"], "only PoorDS4 is included on first use")
s, j = call("/api/payloads/github/repos/remove", post=True, repo="ItsBlurf/PoorDS4")
check(s == 200 and call("/api/payloads/github/repos")[1]["repos"] == [], "an empty saved list stays empty")
for raw, ok in (("https://github.com/fixture/payloads.git/", True), ("fixture/big", True),
                ("github.com/fixture/bfpilot/releases/tag/v9", True), ("bad", False),
                ("a/b/c?x", True), ("../etc", False), ("x/..", False)):
    s, j = call("/api/payloads/github/repos/add", post=True, repo=raw)
    check((s == 200) == ok, f"add repo {raw!r} -> {s}")
s, j = call("/api/payloads/github/repos/add", post=True, repo="FIXTURE/payloads")
check(s == 409, "duplicate repo refused (case-insensitive)")
s, j = call("/api/payloads/github/repos/remove", post=True, repo="a/b")
check(s == 200 and "a/b" not in j["repos"], "remove repo")
s, j = call("/api/payloads/github/repos/remove", post=True, repo="nope/nope")
check(s == 404, "removing an unknown repo reports it")
saved = json.load(open(os.path.join(FIX, "data/BFpilot/github-repos.json")))
check("fixture/payloads" in saved["repos"], "repo list saved")

# ---- releases + download
s, j = call("/api/payloads/github/releases", repo="fixture/payloads")
check(s == 200 and j["releases"][0]["tag"] == "v1.1.0" and not j["stale"], "releases listed")
assets = {a["name"]: a for a in j["releases"][0]["assets"]}
check(set(assets) == {"hello.elf", "tool.bin"} and assets["hello.elf"]["checksum"] == SHA["hello.elf"],
      "only payload assets, with GitHub digest")
s, j = call("/api/payloads/github/releases", repo="fixture/metadata")
versions = {r["tag"]: r["assets"] for r in j["releases"]}
check(s == 200 and set(versions) == {"v1", "v2"} and not versions["v2"],
      "overlong tags and malformed non-null digests are excluded")
check(len(versions["v1"]) == 2 and all(a["checksum"] == "" for a in versions["v1"]),
      "null or absent digests remain available as unchecked assets")
s, _ = call("/api/payloads/github/download", post=True, repo="fixture/metadata", tag="v2", asset="hello.elf")
check(s == 404, "assets with malformed digests cannot be downloaded")

# Two browsers refreshing the same source must not truncate each other's work.
cache_path = os.path.join(ICONS, "fixture_metadata.json")
shared_tmp = cache_path + ".tmp"
with open(shared_tmp, "xb") as f:
    f.write(b"other writer")
with ThreadPoolExecutor(max_workers=2) as pool:
    replies = list(pool.map(lambda _: call("/api/payloads/github/releases", repo="fixture/metadata", refresh=1), range(4)))
check(all(s == 200 and not j["stale"] for s, j in replies) and
      json.load(open(cache_path))["releases"] == replies[-1][1]["releases"],
      "concurrent refreshes leave one complete, readable release list")
check(os.path.exists(shared_tmp) and open(shared_tmp, "rb").read() == b"other writer" and
      not any(".tmp-" in n for n in os.listdir(ICONS)), "each cache writer owns and cleans up its temporary file")
if os.path.exists(shared_tmp):
    os.remove(shared_tmp)
s, j = call("/api/payloads/github/releases", repo="fixture/bfpilot")
check(s == 200 and [a["name"] for a in j["releases"][0]["assets"]] == ["hello.elf"], "BFpilot's own ELF hidden")
s, j = call("/api/payloads/github/releases", repo="fixture/garbage")
check(s == 502, "malformed release data reported")
s, j = call("/api/payloads/github/releases", repo="fixture/missing")
check(s == 404, "unknown repository reported")
fixture_mode(ratelimit=1)
s, j = call("/api/payloads/github/releases", repo="fixture/payloads", refresh=1)
check(s == 200 and j["stale"] and "rate" in j["warning"].lower(), "rate limit keeps the cached list (stale)")
s, j = call("/api/payloads/github/releases", repo="fixture/empty", refresh=1)
check(s == 502 and "rate" in j["error"].lower(), "rate limit without cache is an error")
fixture_mode()
s, j = call("/api/payloads/github/download", post=True, repo="fixture/payloads", tag="v1.1.0", asset="hello.elf")
check(s == 200, "download starts")
j = wait_job()
check(j["state"] == "done" and j["name"] == "hello.elf", f"download finished ({j.get('message')})")
check(sha_file(os.path.join(LIB, "hello.elf")) == SHA["hello.elf"], "downloaded bytes verified")
meta = json.load(open(os.path.join(LIB, ".meta/hello.elf.json")))
check(meta["source"] == "github" and meta["repo"] == "fixture/payloads" and meta["tag"] == "v1.1.0", "github metadata")
# ---- pictures: a GitHub download keeps its project's picture (here the catalog's icon for that project)
saved_icon = os.path.join(LIB, ".meta/hello.elf.icon")
check(os.path.exists(saved_icon) and open(saved_icon, "rb").read() == PICTURES["catalog"],
      "GitHub download kept the project picture from the catalog")
s, j = call("/api/payloads/library")
check([p["icon"] for p in j["payloads"] if p["name"] == "hello.elf"] == [True], "library says hello.elf has a picture")
s, ctype, data = picture("/api/payloads/icon", name="hello.elf")
check(s == 200 and ctype == "image/png" and data == PICTURES["catalog"], "library picture served as PNG")
s, ctype, data = picture("/api/payloads/github/icon", repo="fixture/withicon")
check(s == 200 and ctype == "image/png" and data == PICTURES["raw"], "project icon file found in the repository")
s, ctype, data = picture("/api/payloads/github/icon", repo="https://github.com/fixture/textonly")
check(s == 200 and ctype == "image/gif" and data == PICTURES["avatar"] + b"avatar-fixture", "a file that is not a picture is skipped; profile picture used")
s, ctype, data = picture("/api/payloads/github/icon", repo="fixture/big")
check(s == 200 and data == PICTURES["avatar"] + b"avatar-fixture", "no project icon: owner's profile picture")
before = fixture_hits()
s, ctype, data = picture("/api/payloads/github/icon", repo="Fixture/Big")
check(s == 200 and data == PICTURES["avatar"] + b"avatar-fixture" and fixture_hits() == before, "second look-up comes from the saved copy")
s, _, _ = picture("/api/payloads/github/icon", repo="nobody/x")
check(s == 404 and os.path.exists(os.path.join(ICONS, "nobody~x.none")), "no picture anywhere: 404, remembered for an hour")
before = fixture_hits()
s, _, _ = picture("/api/payloads/github/icon", repo="nobody/x")
check(s == 404 and fixture_hits() == before, "a remembered miss asks GitHub nothing")
fixture_mode(rawdown=1)
s, _, _ = picture("/api/payloads/github/icon", repo="nobody/offline")
check(s == 404 and not os.path.exists(os.path.join(ICONS, "nobody~offline.none")), "without an answer nothing is remembered")
fixture_mode()
for bad in ("../x", "a b/c", "x", "a/..", "a/b%2F..", ""):
    s, _, _ = picture("/api/payloads/github/icon", repo=bad)
    check(s == 400, f"invalid repository refused for pictures: {bad}")
s, _, _ = picture("/api/payloads/icon", name="../payloads.json")
check(s == 400, "picture of an invalid payload name refused")
s, _, _ = picture("/api/payloads/icon", name="missing.elf")
check(s == 404, "picture of a missing payload is 404")
check(not [n for n in os.listdir(ICONS) if n.startswith(".") or n.endswith(".tmp")], "no temporary picture files left")
s, j = call("/api/payloads/github/download", post=True, repo="fixture/payloads", tag="v1.1.0", asset="hello.elf")
check(s == 409 and j.get("conflict"), "download of an existing name asks first")
s, j = call("/api/payloads/github/download", post=True, repo="fixture/payloads", tag="v1.1.0", asset="nope.elf")
check(s == 404, "unknown asset refused")
s, j = call("/api/payloads/github/download", post=True, repo="fixture/bfpilot", tag="v9", asset="bfpilot.elf")
check(s == 400, "BFpilot's own ELF not downloadable into the library")
fixture_mode(corrupt=1)
call("/api/payloads/github/download", post=True, repo="fixture/payloads", tag="v1.1.0", asset="tool.bin")
j = wait_job()
check(j["state"] == "failed" and "checksum" in j["message"].lower(), "corrupt download rejected")
check(not os.path.exists(os.path.join(LIB, "tool.bin")), "nothing saved after checksum failure")
check(not [n for n in os.listdir(LIB) if n.startswith(".part")], "no partial files left")
fixture_mode(evilredirect=1)
call("/api/payloads/github/download", post=True, repo="fixture/payloads", tag="v1.1.0", asset="tool.bin")
j = wait_job()
check(j["state"] == "failed" and not os.path.exists(os.path.join(LIB, "tool.bin")), "redirect off GitHub refused")
call("/api/payloads/github/releases", repo="fixture/big")
fixture_mode(slow=1)
call("/api/payloads/github/download", post=True, repo="fixture/big", tag="v1", asset="big.elf")
time.sleep(1.0)
_, j = call("/api/payloads/job")
check(j["state"] == "running" and 0 < j["done"] < j["total"], "progress reported while downloading")
check(call("/api/control/shutdown", post=True, token="bs5fm-local-reload")[0] == 409,
      "shutdown waits for payload download")
s, _ = call("/api/payloads/github/download", post=True, repo="fixture/payloads", tag="v1.1.0", asset="hello.elf", mode="keep")
check(s == 409, "one download at a time")
call("/api/payloads/job/cancel", post=True)
j = wait_job(15)
check(j["state"] == "cancelled" and not os.path.exists(os.path.join(LIB, "big.elf")), "cancel leaves nothing")
check(not [n for n in os.listdir(LIB) if n.startswith(".part")], "no partial files after cancel")
fixture_mode()
call("/api/payloads/github/download", post=True, repo="fixture/payloads", tag="v1.1.0", asset="tool.bin")
check(wait_job()["state"] == "done", "download after cancel works")

# ---- update check (GitHub)
s, j = call("/api/payloads/updates")
check(s == 200 and j["updates"] == [], "no updates yet")
fixture_mode(newtag="v1.2.0")
s, j = call("/api/payloads/updates", refresh=1)
names = {u["name"]: u for u in j.get("updates", [])}
check("hello.elf" in names and names["hello.elf"]["latest"] == "v1.2.0", "new GitHub release detected for hello.elf")
check("tool.bin" not in names, "file absent from the new release is not flagged")
fixture_mode()

# Stale data must stay unavailable for both payloads from the same repository.
fixture_mode(ratelimit=1)
key = "api.github.com/repos/fixture/payloads/releases"
hits = fixture_hits()[key]
s, j = call("/api/payloads/updates", refresh=1)
check(s == 200 and j["updates"] == [] and j["failed"] == 2 and j["checked"] == 0 and fixture_hits()[key] == hits + 1,
      "one failed refresh cannot claim an update or success for another payload")
fixture_mode()
gh = dict(post=True, repo="fixture/payloads", tag="v1.1.0", asset="hello.elf")
s, _ = call("/api/payloads/github/download", **gh, mode="keep")
copy_name = "hello (2).elf"
check(s == 200 and wait_job()["name"] == copy_name, "GitHub keep both saves the numbered copy")
gh.update(mode="update", tag="v1.2.0")
for target, expected in (("receipt.elf", 409), ("missing.elf", 409), ("", 400), ("../hello.elf", 400), ("tool.bin", 400)):
    s, _ = call("/api/payloads/github/download", **gh, target=target)
    check(s == expected, f"update refuses unrelated or invalid target {target!r}")
s, _ = call("/api/payloads/github/download", **gh, target=copy_name)
check(s == 200 and wait_job()["state"] == "done" and
      json.load(open(os.path.join(LIB, ".meta/hello.elf.json")))["tag"] == "v1.1.0" and
      json.load(open(os.path.join(LIB, ".meta/hello (2).elf.json")))["tag"] == "v1.2.0",
      "GitHub update only replaces the chosen numbered copy")
for relpath in (".meta/hello (2).elf.json", copy_name):
    fixture_mode(pause=1)
    s, _ = call("/api/payloads/github/download", **gh, target=copy_name)
    path = os.path.join(LIB, relpath)
    original = open(path, "rb").read()
    open(path, "wb").write(b"changed since confirmation")
    check(s == 200 and wait_job()["state"] == "failed" and open(path, "rb").read() == b"changed since confirmation",
          f"update preserves concurrent edit to {relpath}")
    open(path, "wb").write(original)
call("/api/payloads/delete", post=True, name=copy_name)
fixture_mode()

# ---- catalogs
s, j = call("/api/payloads/catalogs")
check(s == 200 and j["sources"][0]["default"] and "itsplk.github.io" in j["sources"][0]["url"], "default catalog")
s, j = call("/api/payloads/catalogs/add", post=True, url="http://catalog.example/payloads_v2.json")
check(s == 400, "plain HTTP catalog refused")
s, j = call("/api/payloads/catalogs/add", post=True, url="https://catalog.example/array.json", name="Array")
check(s == 200 and len(j["sources"]) == 2, "custom catalog added")
s, j = call("/api/payloads/catalog", source=0)
items = {p["id"]: p for p in j.get("payloads", [])}
check(s == 200 and j["title"] == "Fixture catalog" and set(items) >= {"hello", "badsum"}
      and "insecure" not in items and j["rejected"] >= 2, "catalog parsed, unsafe items dropped")
s, j = call("/api/payloads/catalog", source=1)
check(s == 200 and len(j["payloads"]) == 2, "bare-array catalog parsed")
s, j = call("/api/payloads/catalog", source=7)
check(s == 404, "unknown catalog index")
s, raw = call("/api/payloads/catalog/icons", source=0)
check(s == 200 and "hello" in raw.get("icons", {}), "catalog icons served")
# Even with no catalog checksum, never replace a payload with an empty or partial response.
tool = os.path.join(LIB, "tool.bin")
prior = sha_file(tool)
for mode, reason in (("empty", "empty"), ("partial", "206")):
    fixture_mode(**{mode: 1})
    s, _ = call("/api/payloads/catalog/download", post=True, source=0, id="tool", mode="replace")
    result = wait_job()
    check(s == 200 and result["state"] == "failed" and reason in result["message"] and sha_file(tool) == prior,
          f"{mode} response after redirect preserves the installed payload")
fixture_mode()
s, j = call("/api/payloads/catalog/download", post=True, source=0, id="badsum", mode="keep")
j = wait_job()
check(j["state"] == "failed" and "checksum" in j["message"].lower(), "catalog checksum mismatch rejected")
s, j = call("/api/payloads/catalog/download", post=True, source=0, id="hello", mode="replace")
j = wait_job()
check(j["state"] == "done", "catalog download replaces after confirmation")
meta = json.load(open(os.path.join(LIB, ".meta/hello.elf.json")))
check(meta["source"] == "catalog" and meta["catalog_id"] == "hello" and meta["version"] == "1.2.0", "catalog metadata")
check(open(os.path.join(LIB, ".meta/hello.elf.icon"), "rb").read() == PICTURES["catalog"], "catalog download kept the catalog icon")
os.remove(os.path.join(LIB, ".meta/hello.elf.icon"))
s, ctype, data = picture("/api/payloads/icon", name="hello.elf")
check(s == 200 and data == PICTURES["catalog"] and os.path.exists(os.path.join(LIB, ".meta/hello.elf.icon")),
      "a lost picture comes back from the saved catalog")
own = os.path.join(FIX, "data/test/payload-src/hello.elf")
original = open(own, "rb").read()  # other tests use this file: put it back after
open(own, "wb").write(b"\x7fELF own build")
s, j = call("/api/payloads/import", post=True, path="/data/test/payload-src/hello.elf", mode="replace")
_, lib = call("/api/payloads/library")
check(s == 200 and not os.path.exists(os.path.join(LIB, ".meta/hello.elf.icon")) and
      [p["icon"] for p in lib["payloads"] if p["name"] == "hello.elf"] == [False], "a replaced payload loses the old picture")
s, _, _ = picture("/api/payloads/icon", name="hello.elf")
check(s == 404, "an imported payload has no picture")
s, j = call("/api/payloads/delete", post=True, name="hello.elf")
check(s == 200 and not [n for n in os.listdir(os.path.join(LIB, ".meta")) if n.startswith("hello.elf")],
      "delete removes details and picture")
open(own, "wb").write(original)
call("/api/payloads/catalog/download", post=True, source=0, id="hello", mode="replace")
check(wait_job()["state"] == "done" and os.path.exists(os.path.join(LIB, ".meta/hello.elf.icon")), "catalog download again, with picture")
s, j = call("/api/payloads/catalog", source=0)
hello = [p for p in j["payloads"] if p["id"] == "hello"][0]
check(hello["installed"] == "hello.elf" and not hello["update"], "catalog shows installed version")
s, _ = call("/api/payloads/catalog/download", post=True, source=0, id="hello", mode="keep")
check(s == 200 and wait_job()["name"] == copy_name, "catalog keep both saves the numbered copy")
s, _ = call("/api/payloads/catalog/download", post=True, source=1, id="hello", mode="update", target=copy_name)
check(s == 409, "catalog update requires matching source URL")
s, _ = call("/api/payloads/catalog/download", post=True, source=0, id="badsum", mode="update", target=copy_name)
check(s == 409, "catalog update requires matching ID")
s, _ = call("/api/payloads/catalog/download", post=True, source=0, id="hello", mode="update", target=copy_name)
check(s == 200 and wait_job()["name"] == copy_name, "catalog update keeps the chosen numbered copy")
call("/api/payloads/delete", post=True, name=copy_name)
details = os.path.join(LIB, ".meta/hello.elf.json")
meta = json.load(open(details))
meta["sha256"] = "1" * 64
json.dump(meta, open(details, "w"))
s, j = call("/api/payloads/catalog", source=0)
check(any(p["id"] == "hello" and p["update"] for p in j["payloads"]), "catalog shows changed checksum at same version")
s, j = call("/api/payloads/updates", refresh=1)
check(any(p["name"] == "hello.elf" for p in j["updates"]), "library agrees about same-version checksum change")
fixture_mode(catalog="garbage")
s, j = call("/api/payloads/catalog", source=0, refresh=1)
check(s == 200 and j["stale"], "broken catalog keeps the cached copy")
s, j = call("/api/payloads/updates", refresh=1)
check(s == 200 and not j["updates"] and j["failed"] == 1 and j["checked"] == 1, "stale catalog excluded from update check")
meta["sha256"] = SHA["hello.elf"]
json.dump(meta, open(details, "w"))
fixture_mode()
for index in (0, 1):
    args = {"catalogKey": "outdated"} if index else {}
    s, _ = call("/api/payloads/catalogs/remove", post=True, index=index, **args)
    check(s == 409, "built-in and stale catalog removals blocked")
s, j = call("/api/payloads/catalogs/remove", post=True, index=1)
check(s == 200 and len(j["sources"]) == 1, "custom catalog removed")
s, j = call("/api/payloads/catalogs/reset", post=True)
check(s == 200 and len(j["sources"]) == 1, "catalog list reset")

# ---- misc
s, j = call("/api/payloads/nope")
check(s == 404, "unknown extras route is 404")
s, j = call("/api/payloads/library", post=True, body=b"x" * 100)
check(s == 200, "a POST body is drained without breaking the connection")
s, j = call("/api/status")
check(s == 200, "server still healthy")

print(f"\n{len(failures)} failures")
sys.exit(1 if failures else 0)
