#!/usr/bin/env python3
"""A move to another drive keeps the original when that drive reports an error or is gone.

A small preloaded library makes fsync fail, or detaches the drive, for folders on it only.
Usage (root, own network and mount namespace, WSL): test_move_sync.py BIN REPO
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.parse
import urllib.request

BIN, REPO = sys.argv[1:3]
BASE = "http://127.0.0.1:5905"
SHIM = r"""
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>
int fsync(int fd) {
  static int (*real)(int);
  struct stat st;
  char link[64], path[1024] = "";
  if(!real) real = (int (*)(int))dlsym(RTLD_NEXT, "fsync");
  if(!fstat(fd, &st) && S_ISDIR(st.st_mode)) {
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    if(readlink(link, path, sizeof(path) - 1) > 0 && strstr(path, "/data/other")) {
      int error = atoi(getenv("BF_FAIL_SYNC"));
      FILE *log = fopen(getenv("BF_SYNC_LOG"), "a");
      if(log) { fprintf(log, "%s\n", path); fclose(log); }
      if(!error) return real(fd);
      if(error == 1000) return umount2("/data/other", MNT_DETACH); /* unplugged */
      errno = error;
      return -1;
    }
  }
  return real(fd);
}
"""
failures = []


def check(ok, label):
    print(("ok   " if ok else "FAIL ") + label, flush=True)
    if not ok:
        failures.append(label)


def call(route, data=None):
    body = urllib.parse.urlencode(data).encode() if data else None
    with urllib.request.urlopen(urllib.request.Request(BASE + route, data=body), timeout=10) as reply:
        return json.loads(reply.read())


def files(folder):
    return {os.path.relpath(os.path.join(d, f), folder): open(os.path.join(d, f), "rb").read()
            for d, _, names in os.walk(folder) for f in names}


root = tempfile.mkdtemp(prefix="bf-move-", dir="/tmp")
shim = os.path.join(root, "shim.so")
subprocess.run(["gcc", "-shared", "-fPIC", "-x", "c", "-", "-o", shim, "-ldl"], input=SHIM, text=True, check=True)
content = {"eboot.bin": os.urandom(3_000_000), "sub/a.txt": b"hi"}
# name, errno (0: the drive is fine), existing folder to merge with, original is kept
cases = [("healthy drive", 0, False, False), ("EIO", 5, False, True), ("drive gone", 6, False, True),
         ("drive full", 28, False, True), ("folder sync not supported", 22, False, False),
         ("EIO while merging", 5, True, True), ("healthy merge", 0, True, False),
         ("unplugged", 1000, False, True), ("unplugged while merging", 1000, True, True)]
for name, error, merge, kept in cases:
    work = tempfile.mkdtemp(dir=root)
    fix = os.path.join(work, "fix")
    subprocess.run([sys.executable, f"{REPO}/scripts/host/make_fixture.py", fix], check=True, stdout=subprocess.DEVNULL)
    source, other = f"{fix}/data/src/Game", f"{fix}/data/other"
    os.makedirs(source + "/sub")
    os.makedirs(other)
    subprocess.run(["mount", "-t", "tmpfs", "-o", "size=50m", "none", other], check=True)
    for path, data in content.items():
        open(os.path.join(source, path), "wb").write(data)
    if merge:
        os.makedirs(other + "/Game")
        open(other + "/Game/old.txt", "wb").write(b"old")
    launcher = os.path.join(work, "run")
    with open(launcher, "w") as f:
        f.write(f"#!/bin/sh\nexport BF_FAIL_SYNC={error} BF_SYNC_LOG=/data/sync.log ASAN_OPTIONS=verify_asan_link_order=0\n" +
                f"export LD_PRELOAD={shim}\n" + f'exec "{os.path.abspath(BIN)}" "$@"\n')
    os.chmod(launcher, 0o755)
    server = subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", launcher, fix, os.path.join(work, "log")])
    try:
        for _ in range(60):
            try:
                call("/api/status")
                break
            except OSError:
                time.sleep(0.2)
        call("/api/fs/move", {"src": "/data/src/Game", "dst": "/data/other", "overwrite": "1" if merge else "0"})
        for _ in range(100):
            job = call("/api/fs/job/status")
            if not job["busy"]:
                break
            time.sleep(0.1)
        message = job.get("error") or ""
        copied = files(other + "/Game")
        # The server has its own mounts, so an unplugged drive still shows here.
        check(all(copied.get(p) == d for p, d in content.items()), f"{name}: the copy is complete")
        check((files(source) == content) if kept else not os.path.exists(source),
              f"{name}: the original is {'kept' if kept else 'removed after the move'}")
        check(message.startswith("Original kept.") if kept else not message, f"{name}: message {message!r}")
        if not error:
            synced = open(fix + "/data/sync.log").read().split()
            check({"/data/other", "/data/other/Game", "/data/other/Game/sub"} <= set(synced),
                  f"{name}: every folder was flushed before the original went")
        if error == 22:
            check(len(open(fix + "/data/sync.log").read().split()) == 2, f"{name}: asked only once per move and target")
        if merge:
            check(copied.get("old.txt") == b"old", f"{name}: other files in the folder stay")
    finally:
        server.terminate()
        server.wait(timeout=10)
        subprocess.run(["umount", other], check=error != 1000, stderr=subprocess.DEVNULL)
shutil.rmtree(root)
print(f"Move sync test failures={len(failures)}")
sys.exit(bool(failures))
