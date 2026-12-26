#!/usr/bin/env python3
"""Host test for SMB copies with several requests on the way at once.

Own Samba server on loopback, optional added delay on that port, whole-file
checks both ways, download, upload, and a server that disappears mid-copy.
Usage (root, WSL): test_smb.py BIN REPO [DELAY_MS] [SIZE_MB]
"""
import hashlib
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

BIN, REPO = sys.argv[1:3]
DELAY = float(sys.argv[3]) if len(sys.argv) > 3 else 0
SIZE = int(sys.argv[4]) if len(sys.argv) > 4 else 64
PORT = 4455
BASE = "http://127.0.0.1:5905"
failures = []
root = tempfile.mkdtemp(prefix="bf-smb-", dir="/tmp")
share, admin, fix = (os.path.join(root, d) for d in ("share", "admin", "fix"))


def check(ok, label):
    print(("ok   " if ok else "FAIL ") + label, flush=True)
    if not ok:
        failures.append(label)


def idle():
    while call("/api/fs/job/status")[1].get("busy"):
        time.sleep(0.05)


def call(route, data=None, **args):
    url = BASE + route + ("?" + urllib.parse.urlencode(args) if args else "")
    if isinstance(data, dict):
        data = urllib.parse.urlencode(data).encode()
    try:
        with urllib.request.urlopen(urllib.request.Request(url, data=data), timeout=120) as r:
            raw = r.read()
            return r.status, (json.loads(raw) if "json" in r.headers.get("Content-Type", "") else raw)
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")
    except urllib.error.URLError as e:
        if isinstance(e.reason, ConnectionRefusedError):
            raise
        return 0, {"error": str(e.reason)}


def job(src, dst, during=None):
    began = time.time()
    s, j = call("/api/fs/copy", {"src": src, "dst": dst, "overwrite": "0"})
    if s != 200:
        return j, 0
    while True:
        _, j = call("/api/fs/job/status")
        if not j.get("busy"):
            return j, time.time() - began
        if time.time() - began > 90:
            return {}, time.time() - began
        if during:
            during(j)
        time.sleep(0.02)


def digest(path):
    return hashlib.sha256(open(path, "rb").read()).hexdigest()


def samba():
    p = subprocess.Popen(["smbd", "--foreground", "--no-process-group", "-s", conf, "-p", str(PORT),
                          "--log-basename", admin], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL, start_new_session=True)
    time.sleep(1.5)
    for _ in range(150):  # a busy PC can take seconds to start it
        try:
            socket.create_connection(("127.0.0.1", PORT), 1).close()
            break
        except OSError:
            time.sleep(0.2)
    return p


def cut_at(command):
    """A port that forwards to Samba and drops the connection instead of the reply to one command."""
    server = socket.create_server(("127.0.0.1", 0))

    def forward(a, b, replies):
        try:
            while True:
                head = a.recv(4, socket.MSG_WAITALL)
                if len(head) < 4:
                    break
                body = a.recv(int.from_bytes(head[1:], "big"), socket.MSG_WAITALL)
                if replies and body[:4] == b"\xfeSMB" and int.from_bytes(body[12:14], "little") == command:
                    break
                b.sendall(head + body)
        except OSError:
            pass
        for s in (a, b):
            try:
                s.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    def serve():
        while True:
            client = server.accept()[0]
            samba_side = socket.create_connection(("127.0.0.1", PORT))
            threading.Thread(target=forward, args=(client, samba_side, False), daemon=True).start()
            threading.Thread(target=forward, args=(samba_side, client, True), daemon=True).start()
    threading.Thread(target=serve, daemon=True).start()
    return server.getsockname()[1]


def kill(p):
    try:
        os.killpg(p.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    p.wait()


for d in (share, admin):
    os.makedirs(d)
os.chmod(root, 0o755)
os.chmod(share, 0o777)
conf = os.path.join(admin, "smb.conf")
open(conf, "w").write(f"""[global]
server role = standalone server
server min protocol = SMB2
interfaces = 127.0.0.1
bind interfaces only = yes
smb ports = {PORT}
state directory = {admin}
cache directory = {admin}
lock directory = {admin}
private dir = {admin}
ncalrpc dir = {admin}/rpc
pid directory = {admin}
map to guest = Bad User
guest account = nobody
load printers = no
disable spoolss = yes
[owned]
path = {share}
guest ok = yes
read only = no
create mask = 0666
directory mask = 0777
""")
subprocess.run([sys.executable, f"{REPO}/scripts/host/make_fixture.py", fix, "--all-features"], check=True, stdout=subprocess.DEVNULL)
big = os.path.join(share, "big.bin")
with open(big, "wb") as f:
    for i in range(SIZE):
        f.write(hashlib.sha256(str(i).encode()).digest() * 32768)
    f.write(b"tail" * 333)
os.chmod(big, 0o666)
open(os.path.join(share, "small.bin"), "wb").write(b"small")
want = digest(big)
subprocess.run(["smbpasswd", "-c", conf, "-a", "-s", "root"], input="only-for-this-test\n" * 2, text=True, check=True,
               stdout=subprocess.DEVNULL)
# Folders on this "drive" cannot be flushed, as on a failing USB drive.
shim = os.path.join(root, "shim.so")
subprocess.run(["gcc", "-shared", "-fPIC", "-x", "c", "-", "-o", shim, "-ldl"], text=True, check=True, input="""
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
int fsync(int fd) {
  struct stat st;
  char link[64], path[1024] = "";
  snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
  if(!fstat(fd, &st) && S_ISDIR(st.st_mode) && readlink(link, path, sizeof(path) - 1) > 0 &&
     strstr(path, "/failing-drive")) { errno = EIO; return -1; }
  return ((int (*)(int))dlsym(RTLD_NEXT, "fsync"))(fd);
}
""")
launcher = os.path.join(root, "run")
open(launcher, "w").write(f'#!/bin/sh\nexport ASAN_OPTIONS="$ASAN_OPTIONS:verify_asan_link_order=0"\nLD_PRELOAD="{shim}" exec "{os.path.abspath(BIN)}" "$@"\n')
os.chmod(launcher, 0o755)
smbd = samba()
server = subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", launcher, fix, os.path.join(root, "server.log")])
try:
    for _ in range(50):
        try:
            call("/api/status")
            break
        except OSError:
            time.sleep(0.2)
    s, j = call("/api/fs/smb/save", {"id": "", "label": "t", "server": f"127.0.0.1:{PORT}", "user": "guest",
                                     "domain": "", "password": "", "dialect": "0", "encrypt": "0",
                                     "allowUnsigned": "1", "replacePassword": "1"})
    check(s == 200, f"connection saved {j}")
    remote = f"/smb/{j['id']}/owned"
    s, j = call("/api/fs/list", path=remote + "/missing")
    check(s == 404 and "not found on the server" in j["error"], f"missing folder is explained: {j.get('error')}")
    s, j = call("/api/fs/smb/save", {"id": "", "label": "off", "server": "127.0.0.1:1", "user": "guest", "domain": "",
                                     "password": "", "dialect": "0", "encrypt": "0", "allowUnsigned": "1",
                                     "replacePassword": "1"})
    s, j = call("/api/fs/list", path=f"/smb/{j['id']}/owned")
    check(s == 502 and "cannot be reached" in j["error"], f"closed server is explained: {j.get('error')}")
    for password, status, text in (("wrong", 403, "password"), ("only-for-this-test", 200, "")):
        s, j = call("/api/fs/smb/save", {"id": "", "label": password, "server": f"127.0.0.1:{PORT}", "user": "root",
                                         "domain": "", "password": password, "dialect": "0", "encrypt": "0",
                                         "allowUnsigned": "0", "replacePassword": "1"})
        saved = j["id"]
        s, j = call("/api/fs/list", path=f"/smb/{saved}/owned")
        check(s == status and text in (j.get("error") or ""), f"login with the password {password!r}: {s} {j.get('error')}")
        call("/api/fs/smb/remove", {"id": saved})
    if DELAY:
        for c in (["qdisc", "add", "dev", "lo", "root", "handle", "1:", "prio"],
                  ["qdisc", "add", "dev", "lo", "parent", "1:3", "handle", "30:", "netem", "delay", f"{DELAY}ms"],
                  ["filter", "add", "dev", "lo", "parent", "1:0", "protocol", "ip", "u32", "match", "ip", "sport",
                   str(PORT), "0xffff", "flowid", "1:3"],
                  ["filter", "add", "dev", "lo", "parent", "1:0", "protocol", "ip", "u32", "match", "ip", "dport",
                   str(PORT), "0xffff", "flowid", "1:3"]):
            subprocess.run(["tc"] + c, check=True)
    os.makedirs(os.path.join(fix, "data/in"))
    j, t = job(remote + "/big.bin", "/data/in")
    check(not j.get("error") and digest(os.path.join(fix, "data/in/big.bin")) == want,
          f"SMB to console is exact: {SIZE / max(t, .001):.0f} MB/s {j.get('error') or ''}")
    j, t = job(remote + "/small.bin", "/data/in")
    check(open(os.path.join(fix, "data/in/small.bin"), "rb").read() == b"small", "small file is exact")
    os.mkdir(os.path.join(share, "out"))
    os.chmod(os.path.join(share, "out"), 0o777)
    j, t = job("/data/in/big.bin", remote + "/out")
    check(not j.get("error") and digest(os.path.join(share, "out/big.bin")) == want,
          f"console to SMB is exact: {SIZE / max(t, .001):.0f} MB/s {j.get('error') or ''}")
    began = time.time()
    s, raw = call("/fs" + remote + "/big.bin")
    check(s == 200 and hashlib.sha256(raw).hexdigest() == want, f"download is exact: {SIZE / (time.time() - began):.0f} MB/s")
    idle()
    s, j = call("/api/fs/upload", raw, path=remote + "/out", filename="up.bin")
    check(s == 200 and digest(os.path.join(share, "out/up.bin")) == want, f"upload is exact {j.get('averageMBps')} MB/s {s} {j.get('error')}")
    s, j = call("/api/fs/upload", b"x", path=remote + "/out", filename="up.bin")
    check(s == 409 and digest(os.path.join(share, "out/up.bin")) == want, "upload does not replace without asking")
    s, _ = call("/api/fs/upload", b"x", path=remote + "/out", filename="up.bin", overwrite=1)
    check(s == 200 and os.path.getsize(os.path.join(share, "out/up.bin")) == 1, "confirmed replacement works on SMB")
    s, j = call("/api/fs/upload/check", urllib.parse.urlencode(
        [("path", remote + "/out/none.bin"), ("path", remote + "/out/up.bin")]).encode())
    check(s == 200 and [e["index"] for e in j["existing"]] == [1], f"upload check works on SMB {j}")
    # Several items as one job, with a name that is taken on the share.
    def batch(verb, pairs):
        s, j = call("/api/fs/batch", urllib.parse.urlencode([("verb", verb)] + pairs).encode())
        idle()
        return s, j if s != 200 else call("/api/fs/job/status")[1]
    two = [("path", "/data/in/big.bin"), ("path", "/data/in/small.bin")]
    s, j = batch("copy", [("dst", remote + "/out")] + two)
    check(s == 409 and j["conflicts"] == [0], f"taken name on the share is reported {s} {j}")
    s, j = batch("copy", [("dst", remote + "/out")] + two[:1] + [("replace", "1")] + two[1:])
    check(s == 200 and not j["error"] and digest(os.path.join(share, "out/big.bin")) == want and
          os.path.getsize(os.path.join(share, "out/small.bin")) == 5, f"several items to SMB {j.get('error')}")
    s, j = batch("delete", [("path", remote + "/out/small.bin"), ("path", remote + "/out/up.bin")])
    check(s == 200 and not j["error"] and os.listdir(os.path.join(share, "out")) == ["big.bin"],
          f"several items deleted on SMB {j.get('error')}")
    # A move must verify every published byte before retiring its source.
    # Merge targets can already contain unrelated files.
    incoming = os.path.join(fix, "data/in/merge")
    merged = os.path.join(share, "out/merge")
    os.makedirs(os.path.join(incoming, "empty"))
    os.mkdir(merged)
    os.chmod(merged, 0o777)
    with open(os.path.join(merged, "keep.bin"), "wb") as f:
        f.write(b"unrelated")
    with open(os.path.join(incoming, "new.bin"), "wb") as f:
        f.write(b"verified" * 16384)
    s, j = batch("move", [("dst", remote + "/out"), ("path", "/data/in/merge"), ("replace", "1")])
    check(s == 200 and not j["error"] and not os.path.exists(incoming)
          and os.path.isdir(os.path.join(merged, "empty"))
          and open(os.path.join(merged, "keep.bin"), "rb").read() == b"unrelated"
          and open(os.path.join(merged, "new.bin"), "rb").read() == b"verified" * 16384,
          f"verified SMB merge preserves unrelated files {j.get('error')}")
    s, j = batch("move", [("dst", "/data/in"), ("path", remote + "/out/merge/new.bin")])
    check(s == 200 and not j["error"] and not os.path.exists(os.path.join(merged, "new.bin"))
          and open(os.path.join(fix, "data/in/new.bin"), "rb").read() == b"verified" * 16384,
          f"verified SMB move back to local storage {j.get('error')}")
    os.makedirs(os.path.join(merged, "sub"))
    os.chmod(os.path.join(merged, "sub"), 0o777)
    open(os.path.join(merged, "sub/deep.bin"), "wb").write(b"deep")
    os.makedirs(os.path.join(fix, "data/failing-drive"))
    s, j = batch("move", [("dst", "/data/failing-drive"), ("path", remote + "/out/merge")])
    check(s == 200 and j["error"].startswith("Original kept.") and os.path.exists(os.path.join(merged, "sub/deep.bin"))
          and os.path.exists(os.path.join(merged, "keep.bin")), f"the original stays when the drive fails: {j['error']!r}")
    # Packages on the share are found when asked for.
    os.makedirs(os.path.join(share, "pkg/sub"))
    shutil.copy(os.path.join(fix, "data/pkg/Fixture Data Game.pkg"), os.path.join(share, "pkg/sub/Net.pkg"))
    os.system(f"chmod -R a+rX {share}/pkg")
    urllib.request.urlopen(urllib.request.Request(BASE + "/api/packages/scan-network", data=b"",
                                                  headers={"X-BFpilot-Action": "extras"})).read()
    while True:
        _, j = call("/api/packages/list")
        if not j["scanning"]:
            break
        time.sleep(0.1)
    found = [(p["place"], p["path"], bool(p["title_id"])) for p in j["packages"] if p.get("place")]
    check(found == [("t", remote + "/pkg/sub/Net.pkg", True)], f"package on the share {found} {j['note']}")
    # The receiver pauses longer than the library's 10 s timeout.
    with urllib.request.urlopen(BASE + "/fs" + remote + "/big.bin", timeout=60) as r:
        seen = hashlib.sha256(r.read(1 << 20))
        time.sleep(13)
        try:
            for part in iter(lambda: r.read(1 << 20), b""):
                seen.update(part)
        except OSError as e:
            check(False, f"paused download broke: {e}")
    check(seen.hexdigest() == want, "a download paused for 13 s is exact")
    idle()
    # The server disappears in the middle of each direction.
    for label, src, dst in (("read", remote + "/big.bin", "/data/lost"), ("write", "/data/in/big.bin", remote + "/lost")):
        os.makedirs(os.path.join(fix, "data/lost") if label == "read" else os.path.join(share, "lost"), exist_ok=True)
        if label == "write":
            os.chmod(os.path.join(share, "lost"), 0o777)
        state = {}

        def cut(j):
            if not state and int(j.get("copiedBytes", j.get("copied_bytes", 0)) or 0) > 4 << 20:
                state["cut"] = True
                kill(smbd)
        j, t = job(src, dst, cut)
        check(state and j.get("error"), f"lost server during {label} is an error after {t:.1f} s: {j.get('error')}")
        check(call("/api/status")[0] == 200, "BFpilot still answers")
        if state:
            smbd = samba()
        left = [f for _, _, fs in os.walk(os.path.join(fix, "data/lost")) for f in fs]
        check(not left, f"no partial file under the final name {left}")
    # The server disappears while one request waits for its answer.
    for command, label, upload in ((0x07, "the final flush", True), (0x10, "a file check", False)):
        s, j = call("/api/fs/smb/save", {"id": "", "label": "cut", "server": f"127.0.0.1:{cut_at(command)}", "user": "guest",
                                         "domain": "", "password": "", "dialect": "0", "encrypt": "0",
                                         "allowUnsigned": "1", "replacePassword": "1"})
        cut_share, saved = f"/smb/{j['id']}/owned", j["id"]
        open(os.path.join(fix, "data/in/cut.bin"), "wb").write(b"cut")
        j, t = job(*(("/data/in/cut.bin", cut_share + "/lost") if upload else (cut_share + "/small.bin", "/data/lost")))
        alive = True
        try:
            alive = call("/api/status")[0] == 200
        except OSError:
            alive = False
        check(alive and j.get("error"), f"server lost during {label}: {j.get('error')} BFpilot {'answers' if alive else 'ended'}")
        call("/api/fs/smb/remove", {"id": saved})
    # The server stops answering but the connection stays open.
    frozen = []

    def freeze(j):
        if not frozen and int(j.get("copiedBytes", j.get("copied_bytes", 0)) or 0) > 4 << 20:
            frozen.append(1)
            os.killpg(smbd.pid, signal.SIGSTOP)
    j, t = job(remote + "/big.bin", "/data/lost", freeze)
    check(frozen and j.get("error") and t < 45, f"silent server ends the copy after {t:.1f} s: {j.get('error')}")
    os.killpg(smbd.pid, signal.SIGCONT)
    for _ in range(4):  # often stops halfway through a reply
        frozen.clear()
        j, t = job(remote + "/big.bin", "/data/lost", freeze)
        check(frozen and j.get("error") and t < 45, f"silent server again: {t:.1f} s {j.get('error')}")
        os.killpg(smbd.pid, signal.SIGCONT)
    j, t = job(remote + "/big.bin", "/data/lost")
    check(not j.get("error") and digest(os.path.join(fix, "data/lost/big.bin")) == want, "copy works again afterwards")
finally:
    if DELAY:
        subprocess.run(["tc", "qdisc", "del", "dev", "lo", "root"])
    server.terminate()
    server.wait(timeout=10)
    kill(smbd)
    log = open(os.path.join(root, "server.log"), errors="replace").read()
    for line in [l for l in log.splitlines() if "ERROR: " in l or "runtime error" in l][:5]:
        check(False, line)
    if failures:
        print("\n".join(log.splitlines()[-25:]))
    shutil.rmtree(root)
print(f"smb test failures={len(failures)}")
sys.exit(bool(failures))
