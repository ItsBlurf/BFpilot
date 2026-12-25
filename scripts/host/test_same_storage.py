#!/usr/bin/env python3
"""The PS5 shows its storage as /data and as /user/data, with a device number for each.
Moving something onto itself through the other name must never remove it.

Usage (root, own network and mount namespace, WSL): test_same_storage.py BIN REPO
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

BIN, REPO = sys.argv[1:3]
BASE = "http://127.0.0.1:5905"
SHIM = r"""
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define REAL(name) static __typeof__(&name) real; if(!real) real = (__typeof__(&name))dlsym(RTLD_NEXT, #name)
static int user(const char *p) { return !strncmp(p, "/user", 5) && (!p[5] || p[5] == '/'); }
static int user_fd(int fd) {
  char link[64], path[1024] = "";
  snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
  return readlink(link, path, sizeof(path) - 1) > 0 && user(path);
}
int stat(const char *p, struct stat *s) { REAL(stat); int rc = real(p, s); if(!rc && user(p)) s->st_dev = 0; return rc; }
int lstat(const char *p, struct stat *s) { REAL(lstat); int rc = real(p, s); if(!rc && user(p)) s->st_dev = 0; return rc; }
int fstat(int f, struct stat *s) { REAL(fstat); int rc = real(f, s); if(!rc && user_fd(f)) s->st_dev = 0; return rc; }
int fstatat(int d, const char *p, struct stat *s, int flags) {
  REAL(fstatat);
  int rc = real(d, p, s, flags);
  if(!rc && (*p == '/' ? user(p) : d != AT_FDCWD && user_fd(d))) s->st_dev = 0;
  return rc;
}
"""
failures = []


def check(ok, label):
    print(("ok   " if ok else "FAIL ") + label, flush=True)
    if not ok:
        failures.append(label)


def call(route, data=None):
    body = urllib.parse.urlencode(data).encode() if data else None
    try:
        with urllib.request.urlopen(urllib.request.Request(BASE + route, data=body), timeout=10) as reply:
            return json.loads(reply.read())
    except urllib.error.HTTPError as error:
        return json.loads(error.read())


def job(verb, src, dst, overwrite):
    started = call("/api/fs/" + verb, {"src": src, "dst": dst, "overwrite": overwrite})
    if not started["ok"]:
        return started["error"]
    for _ in range(400):
        state = call("/api/fs/job/status")
        if not state["busy"]:
            return state["error"]
        time.sleep(0.05)
    return "still busy"


def tree(top):
    return sorted(os.path.join(d, n) for d, folders, names in os.walk(top) for n in folders + names)


root = tempfile.mkdtemp(prefix="bf-same-", dir="/tmp")
fix = os.path.join(root, "fix")
subprocess.run([sys.executable, f"{REPO}/scripts/host/make_fixture.py", fix], check=True, stdout=subprocess.DEVNULL)
os.rename(fix + "/data", fix + "/user/data")
os.mkdir(fix + "/data")
subprocess.run(["mount", "--bind", fix + "/user/data", fix + "/data"], check=True)
shim = os.path.join(root, "shim.so")
subprocess.run(["gcc", "-shared", "-fPIC", "-x", "c", "-", "-o", shim, "-ldl"], input=SHIM, text=True, check=True)
launcher = os.path.join(root, "run")
with open(launcher, "w") as f:
    f.write(f'#!/bin/sh\nexport ASAN_OPTIONS=verify_asan_link_order=0 LD_PRELOAD={shim}\nexec "{os.path.abspath(BIN)}" "$@"\n')
os.chmod(launcher, 0o755)
work = fix + "/data/w"
server = subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", launcher, fix, os.path.join(root, "log")])
try:
    for _ in range(60):
        try:
            call("/api/status")
            break
        except OSError:
            time.sleep(0.2)
    os.makedirs(work + "/empty/a/b")
    os.makedirs(work + "/full/sub")
    open(work + "/full/sub/x", "wb").write(b"x" * 5000)
    open(work + "/save.bin", "wb").write(b"precious")
    before = tree(work)
    for src, dst in (("/data/w", "/user/data/w"), ("/user/data/w", "/data/w")):
        for name in ("empty", "full", "save.bin"):
            for overwrite in ("0", "1"):
                error = job("move", f"{src}/{name}", dst, overwrite)
                check(error and tree(work) == before, f"{src}/{name} onto itself, replace={overwrite}: {error!r}")
        for verb in ("copy", "move"):
            error = job(verb, f"{src}/full", f"{dst}/full/sub", "1")
            check(error == "refusing to place a folder inside itself" and tree(work) == before, f"{verb} into itself: {error!r}")
    error = job("move", "/data/w/full", "/user/data/elsewhere", "0")
    check(not error and os.path.getsize(fix + "/data/elsewhere/full/sub/x") == 5000 and not os.path.exists(work + "/full"),
          f"a real move between the two names works {error}")
finally:
    server.terminate()
    server.wait(timeout=10)
    subprocess.run(["umount", fix + "/data"], check=True)
shutil.rmtree(root)
print(f"Same storage test failures={len(failures)}")
sys.exit(bool(failures))
