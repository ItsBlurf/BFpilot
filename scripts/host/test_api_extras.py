#!/usr/bin/env python3
"""Host API test for the 0.5.0 extras (Payloads, GitHub, catalog, Running).

Runs against the host server started by scripts/host/run_extras_suite.sh, with
the TLS fixture standing in for GitHub/catalog hosts and fake_elfldr standing
in for the loader. Usage: test_api_extras.py FIXTURE_ROOT FAKE_DIR TLS_WORK
"""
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

# ---- launch + running
before = len(received())
s, j = call("/api/payloads/launch", post=True, name="receipt.elf")
check(s == 200, "launch sends the payload")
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
check(s == 200 and "itsPLK/ps5-payload-manager" in j["repos"] and not any("BFpilot" in r for r in j["repos"]),
      "default repository list (without BFpilot)")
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
s, j = call("/api/payloads/catalog/download", post=True, source=0, id="badsum", mode="keep")
j = wait_job()
check(j["state"] == "failed" and "checksum" in j["message"].lower(), "catalog checksum mismatch rejected")
s, j = call("/api/payloads/catalog/download", post=True, source=0, id="hello", mode="replace")
j = wait_job()
check(j["state"] == "done", "catalog download replaces after confirmation")
meta = json.load(open(os.path.join(LIB, ".meta/hello.elf.json")))
check(meta["source"] == "catalog" and meta["catalog_id"] == "hello" and meta["version"] == "1.2.0", "catalog metadata")
s, j = call("/api/payloads/catalog", source=0)
hello = [p for p in j["payloads"] if p["id"] == "hello"][0]
check(hello["installed"] == "hello.elf" and not hello["update"], "catalog shows installed version")
fixture_mode(catalog="garbage")
s, j = call("/api/payloads/catalog", source=0, refresh=1)
check(s == 200 and j["stale"], "broken catalog keeps the cached copy")
fixture_mode()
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
