#!/usr/bin/env python3
"""Host test for the percentage and the early space check of folder copies.

Usage: test_copy_plan.py FIXTURE_ROOT (the host server must be running, with a
20 MB drive mounted at data/plan-small before it started)
"""
import json
import os
import shutil
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

ROOT = os.path.join(sys.argv[1], "data/plan-test")
SMALL = os.path.join(sys.argv[1], "data/plan-small")
BASE = "http://127.0.0.1:5905"
failures = []


def check(cond, label):
    print(("ok   " if cond else "FAIL ") + label, flush=True)
    if not cond:
        failures.append(label)


def call(route, pairs=None):
    data = urllib.parse.urlencode(pairs).encode() if pairs is not None else None
    try:
        with urllib.request.urlopen(urllib.request.Request(BASE + route, data=data), timeout=30) as r:
            return r.status, json.loads(r.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def copy(src, dst):
    began = time.time()
    s, j = call("/api/fs/copy", {"src": src, "dst": dst, "overwrite": "0"})
    assert s == 200, j
    seen = []
    while True:
        j = call("/api/fs/job/status")[1]
        if not j["busy"]:
            return j, seen, time.time() - began
        seen.append(j)
        time.sleep(0.01)


shutil.rmtree(ROOT, ignore_errors=True)
os.makedirs(ROOT)
total = 0
for n in range(1500):
    path = os.path.join(ROOT, f"tree/d{n % 40}/f{n}")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, "wb").write(b"q" * 40000)
    total += 40000
try:
    j, seen, took = copy("/data/plan-test/tree", "/data/plan-test/out")
    known = [s for s in seen if s["totalKnown"]]
    check(not j["error"] and j["doneFiles"] == 1500 and j["totalBytes"] == total, f"copy finishes {j['error']}")
    check(known and all(s["totalBytes"] == total and s["totalFiles"] == 1500 for s in known),
          f"full size is known after {seen.index(known[0]) + 1 if known else 0} of {len(seen)} looks")
    check(known and known[0]["copiedBytes"] < total / 2, "the percentage is there in the first half")
    j, seen, took = copy("/data/plan-test/tree", "/data/plan-small")
    check("Not enough free space" in j["error"] and j["copiedBytes"] < 20 << 20,
          f"a folder that cannot fit stops early: {j['error']} after {j['copiedBytes'] >> 20} MB")
    check(os.listdir(SMALL) in ([], [".bfpilot-staging"]), f"nothing is left behind {os.listdir(SMALL)}")
    shutil.rmtree(os.path.join(ROOT, "tree/d0"))
    for n in range(2, 40):
        shutil.rmtree(os.path.join(ROOT, f"tree/d{n}"), ignore_errors=True)
    j, seen, took = copy("/data/plan-test/tree", "/data/plan-small")
    check(not j["error"], f"a folder that fits still copies {j['error']}")
    with open(os.path.join(ROOT, "one"), "wb") as f:
        f.truncate(400 << 20)
    j, seen, took = copy("/data/plan-test/one", "/data/plan-test/out")
    check(not j["error"] and all(s["totalBytes"] == 400 << 20 for s in seen if s["totalKnown"]) and
          any(s["totalKnown"] and s["copiedBytes"] < 400 << 20 for s in seen), "a single file shows its size at once")
finally:
    shutil.rmtree(ROOT)
print(f"copy plan test failures={len(failures)}")
sys.exit(1 if failures else 0)
