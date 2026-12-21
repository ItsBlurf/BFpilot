#!/usr/bin/env python3
"""Host test for copy, move and delete of several items as one job.

Usage: test_batch.py FIXTURE_ROOT (the host server must be running)
"""
import json
import os
import shutil
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

ROOT = os.path.join(sys.argv[1], "data/batch-test")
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


def batch(verb, paths, dst=None, replace=()):
    pairs = [("verb", verb)] + ([("dst", dst)] if dst else [])
    for i, path in enumerate(paths):
        pairs.append(("path", path))
        if i in replace:
            pairs.append(("replace", "1"))
    return call("/api/fs/batch", pairs)


def idle():
    seen = set()
    while True:
        j = call("/api/fs/job/status")[1]
        seen.add((j["batchIndex"], j["batchTotal"]))
        if not j["busy"]:
            return j, seen
        time.sleep(0.005)


def put(name, data=b"x"):
    path = os.path.join(ROOT, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, "wb").write(data)


def has(name):
    return os.path.lexists(os.path.join(ROOT, name))


def read(name):
    return open(os.path.join(ROOT, name), "rb").read()


shutil.rmtree(ROOT, ignore_errors=True)
V = "/data/batch-test/"
for n in range(40):
    put(f"in/f{n}", os.urandom(300000))
put("in/dir/a/b", b"deep")
os.makedirs(os.path.join(ROOT, "out"))
names = [f"f{n}" for n in range(40)] + ["dir"]

s, j = batch("copy", [V + "in/" + n for n in names], V + "out")
check(s == 200 and j["count"] == 41, f"copy starts {s} {j}")
s2, j2 = batch("delete", [V + "in/f0", V + "in/f1"])
check(s2 == 409 and has("in/f0"), "a second job is refused while the first runs")
j, seen = idle()
check(not j["error"] and (j["batchIndex"], j["batchTotal"]) == (41, 41), f"copy finishes {j['error']}")
check(all(read("in/" + n) == read("out/" + n) for n in names[:-1]) and read("out/dir/a/b") == b"deep",
      "all copies are exact")

put("in/f0", b"new0")
put("in/f1", b"new1")
before = read("out/f1")
put("in/new", b"n")
s, j = batch("copy", [V + "in/f0", V + "in/f1", V + "in/new"], V + "out")
check(s == 409 and j["conflicts"] == [0, 1], f"taken names are listed {s} {j}")
check(read("out/f1") == before, "nothing is replaced without approval")
s, j = batch("copy", [V + "in/f0", V + "in/new"], V + "out", replace=(0,))
j, _ = idle()
check(not j["error"] and read("out/f0") == b"new0" and has("out/new") and read("out/f1") == before,
      "only the approved file is replaced")
put("in2/f5", b"other")
s, j = batch("copy", [V + "in/f5", V + "in2/f5"], V + "out3")
check(s == 409 and "same name" in j["error"] and "conflicts" not in j,
      "two incoming names cannot be resolved by overwriting")
for action in ("copy", "move"):
    for approved in ((), (1,), (0, 1)):
        s, j = batch(action, [V + "in/f5", V + "in2/f5"], V + "out3", replace=approved)
        check(s == 409 and has("in/f5") and read("in2/f5") == b"other" and not has("out3/f5"),
              f"{action} refuses duplicate names before writing {approved}")

os.makedirs(os.path.join(ROOT, "moved"))
s, j = batch("move", [V + "in/" + n for n in names], V + "moved")
j, _ = idle()
check(not j["error"] and has("moved/dir/a/b") and not has("in/f3") and not has("in/dir"), f"move {j['error']}")

s, j = batch("delete", [V + "moved/f0", V + "moved/gone", V + "moved/f1"])
check(s == 409 and j.get("error") and has("moved/f0") and has("moved/f1"),
      "a missing source stops the batch before any deletion")
s, j = batch("delete", [V + "moved/" + n for n in names])
j, _ = idle()
check(not j["error"] and os.listdir(os.path.join(ROOT, "moved")) == [], "delete removes every item")

for n in range(60):
    put(f"big/f{n}", b"z" * 4000000)
s, receipt = batch("copy", [V + f"big/f{n}" for n in range(60)], V + "cancelled")
s, _ = call("/api/fs/job/cancel?jobId=" + str(receipt["jobId"] - 1))
check(s == 409, "a late cancel cannot stop the next transfer")
s, _ = call("/api/fs/job/cancel?jobId=" + str(receipt["jobId"]))
check(s == 200, "cancel is accepted")
j, _ = idle()
count = len([n for n in os.listdir(os.path.join(ROOT, "cancelled"))
             if n.startswith("f")]) if has("cancelled") else 0
check(j["error"] and count < 60, f"cancel stops the whole list after {count} files: {j['error']}")

for label, args in {
    "protected folder": ("delete", [V + "big", "/data"]),
    "network connection": ("copy", ["/net/0123456789abcdef/a", V + "big/f1"], V + "out"),
    "unknown verb": ("chmod", [V + "big/f1"]),
    "empty list": ("delete", []),
    "missing target": ("copy", [V + "big/f1"]),
    "path with ..": ("delete", [V + "big/f1", V + "../x"]),
}.items():
    s, j = batch(*args)
    check(s == 400 and has("big/f1"), f"{label} is refused: {s} {j.get('error')}")
s, j = batch("delete", [V + "big/f1"] * 2049)
check(s == 413 and has("big/f1"), "more than 2048 items are refused")
s, j = call("/api/fs/copy", [("src", V + "big/f1"), ("dst", V + "single"), ("overwrite", "0")])
j, _ = idle()
check(not j["error"] and has("single/f1") and j["batchTotal"] == 0, "a single copy still works after a batch")
s, j = call("/api/fs/upload/check", [("path", "/data/../x"), ("path", "/data/" + "n" * 1100),
                                     ("path", V + "single/f1/below"), ("path", V + "single/f1")])
check(s == 200 and [e["index"] for e in j["existing"]] == [3], f"a bad name does not stop the upload check {s} {j}")
put("taken-a", b"1")
put("taken-b", b"2")
s, j = call("/api/fs/rename?" + urllib.parse.urlencode({"src": V + "taken-a", "dst": V + "taken-b"}))
check(s == 409 and read("taken-b") == b"2", "rename does not replace a file")
put("\u00c9t\u00e9", b"1")
put("\u00e9t\u00c9", b"1")
s, j = call("/api/fs/rename?" + urllib.parse.urlencode({"src": V + "\u00c9t\u00e9", "dst": V + "\u00e9t\u00c9"}))
check(s == 409 and has("\u00c9t\u00e9"), "two files whose names differ only in case stay two files")
shutil.rmtree(ROOT)
print(f"batch test failures={len(failures)}")
sys.exit(1 if failures else 0)
