#!/usr/bin/env python3
"""Host test for large FTP, WebDAV and browser transfers to the console.

Usage (root, needs pyftpdlib): test_net_copy.py BIN REPO [SIZE_MB]
"""
import hashlib
import http.client
import http.server
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from email.utils import formatdate

BIN, REPO = sys.argv[1:3]
SIZE = int(sys.argv[3]) if len(sys.argv) > 3 else 300
BASE = "http://127.0.0.1:5905"
failures = []
root = tempfile.mkdtemp(prefix="bf-net-", dir="/tmp")
share, fix = os.path.join(root, "share"), os.path.join(root, "fix")


def check(cond, label):
    print(("ok   " if cond else "FAIL ") + label, flush=True)
    if not cond:
        failures.append(label)


def call(route, data=None, **args):
    url = BASE + route + ("?" + urllib.parse.urlencode(args) if args else "")
    if isinstance(data, dict):
        data = urllib.parse.urlencode(data).encode()
    try:
        with urllib.request.urlopen(urllib.request.Request(url, data=data), timeout=120) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def digest(path):
    return hashlib.sha256(open(path, "rb").read()).hexdigest()


def copy(src, dst, during=None):
    began = time.time()
    s, j = call("/api/fs/copy", {"src": src, "dst": dst, "overwrite": "0"})
    if s != 200:
        return j, 1
    while True:
        j = call("/api/fs/job/status")[1]
        if not j["busy"]:
            return j, time.time() - began
        if during:
            during(j)
        time.sleep(0.01)


listing_requested = threading.Event()
allow_listing = threading.Event()
allow_listing.set()


class Dav(http.server.BaseHTTPRequestHandler):
    """Read-only WebDAV, enough for listing and reading."""
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def handle(self):
        try:
            super().handle()
        except ConnectionError:
            pass

    def local(self):
        return os.path.join(share, urllib.parse.unquote(self.path).strip("/"))

    def entry(self, url, path):
        st = os.stat(path)
        kind = "<D:collection/>" if os.path.isdir(path) else ""
        return (f"<D:response><D:href>{urllib.parse.quote(url)}</D:href><D:propstat><D:prop>"
                f"<D:resourcetype>{kind}</D:resourcetype><D:getcontentlength>{st.st_size}</D:getcontentlength>"
                f"<D:getlastmodified>{formatdate(st.st_mtime, usegmt=True)}</D:getlastmodified></D:prop>"
                "<D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>")

    def do_PROPFIND(self):
        if not allow_listing.is_set():
            listing_requested.set()
            if not allow_listing.wait(timeout=10):
                return self.send_error(503)
        self.rfile.read(int(self.headers.get("Content-Length", 0)))
        path = self.local()
        if not os.path.exists(path):
            return self.send_error(404)
        here = "/" + urllib.parse.unquote(self.path).strip("/")
        items = [self.entry(here + ("/" if os.path.isdir(path) and here != "/" else ""), path)]
        if os.path.isdir(path) and self.headers.get("Depth") != "0":
            for name in sorted(os.listdir(path)):
                child = os.path.join(path, name)
                items.append(self.entry(here.rstrip("/") + "/" + name + ("/" if os.path.isdir(child) else ""), child))
        body = ('<?xml version="1.0"?><D:multistatus xmlns:D="DAV:">' + "".join(items) + "</D:multistatus>").encode()
        self.send_response(207)
        self.send_header("Content-Type", "application/xml")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path = self.local()
        size = os.path.getsize(path)
        first, last = 0, size - 1
        if self.headers.get("Range"):
            a, b = self.headers["Range"].split("=")[1].split("-")
            first, last = int(a), min(int(b or last), last)
            self.send_response(206)
            self.send_header("Content-Range", f"bytes {first}-{last}/{size}")
        else:
            self.send_response(200)
        self.send_header("Content-Length", str(last - first + 1))
        self.send_header("Last-Modified", formatdate(os.stat(path).st_mtime, usegmt=True))
        self.end_headers()
        with open(path, "rb") as f:
            f.seek(first)
            left = last - first + 1
            while left:
                data = f.read(min(left, 1 << 20))
                self.wfile.write(data)
                left -= len(data)


def ftp_server():
    code = ("import sys\nfrom pyftpdlib.authorizers import DummyAuthorizer\nfrom pyftpdlib.handlers import FTPHandler\n"
            "from pyftpdlib.servers import FTPServer\na=DummyAuthorizer(); a.add_anonymous(sys.argv[1])\n"
            "FTPHandler.authorizer=a\nFTPServer(('127.0.0.1',2121),FTPHandler).serve_forever()\n")
    return subprocess.Popen([sys.executable, "-c", code, share], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


os.makedirs(os.path.join(share, "folder/deep"))
big = os.path.join(share, "big.bin")
with open(big, "wb") as f:
    for i in range(SIZE):
        f.write(hashlib.sha256(str(i).encode()).digest() * 32768)
    f.write(b"tail" * 333)
want = digest(big)
for n in range(5):
    open(os.path.join(share, f"folder/deep/f{n}"), "wb").write(os.urandom(3_000_000 * n + 7))
subprocess.run([sys.executable, f"{REPO}/scripts/host/make_fixture.py", fix, "--all-features"], check=True, stdout=subprocess.DEVNULL)
for name in ("Top.pkg", "PKG/a/Deep.pkg", "other/Hidden.pkg", "PKG/a/b/c/d/TooDeep.pkg"):
    os.makedirs(os.path.dirname(os.path.join(share, name)), exist_ok=True)
    shutil.copy(f"{fix}/data/pkg/Fixture Data Game.pkg", os.path.join(share, name))
os.system(f"chmod -R a+rX {root}")
time.sleep(0.5)
web = http.server.ThreadingHTTPServer(("127.0.0.1", 8088), Dav)
threading.Thread(target=web.serve_forever, daemon=True).start()
ftp = ftp_server()
for _ in range(150):  # a busy PC can take seconds to start it
    try:
        socket.create_connection(("127.0.0.1", 2121), 1).close()
        break
    except OSError:
        time.sleep(0.2)
# For speed comparisons: BF_PRELOAD slows the drive, BF_LINK is a netem setting.
env = dict(os.environ, **({"LD_PRELOAD": os.environ["BF_PRELOAD"]} if "BF_PRELOAD" in os.environ else {}))
link = os.environ.get("BF_LINK")
if link:
    subprocess.run(["tc", "qdisc", "add", "dev", "lo", "root", "netem"] + link.split(), check=True)
server = subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", BIN, fix, os.path.join(root, "server.log")], env=env)
try:
    for _ in range(50):
        try:
            call("/api/status")
            break
        except OSError:
            time.sleep(0.2)
    for protocol, address in (("ftp", "127.0.0.1:2121"), ("webdav", "127.0.0.1:8088")):
        s, j = call("/api/fs/net/save", {"protocol": protocol, "server": address, "base": "/", "label": protocol})
        check(s == 200, f"{protocol} connection saved {j}")
        remote, out = j["path"], f"/data/from-{protocol}"
        j, t = copy(remote + "/big.bin", out)
        check(not j.get("error") and digest(f"{fix}{out}/big.bin") == want,
              f"{protocol} large file is exact: {SIZE / t:.0f} MB/s {j.get('error')}")
        j, t = copy(remote + "/folder", out)
        check(not j.get("error") and all(digest(f"{fix}{out}/folder/deep/f{n}") == digest(f"{share}/folder/deep/f{n}")
                                         for n in range(5)), f"{protocol} folder is exact {j.get('error')}")

        def stop(j):
            if j["copiedBytes"] > 20 << 20 and not j["cancelling"]:
                call("/api/fs/job/cancel")
        j, t = copy(remote + "/big.bin", out + "-cancelled", stop)
        left = [f for _, _, fs in os.walk(f"{fix}{out}-cancelled") for f in fs]
        check(j.get("error") and not left, f"{protocol} cancel leaves nothing: {j.get('error')} {left}")
        # Archives on a share are refused with a message a user understands.
        s, j = call("/api/fs/archive/prepare", {"src": remote + "/big.zip", "dst": "/data/x", "password": "", "threads": "0", "nice": "0", "cleanupPartial": "1"})
        check(s == 400 and j.get("error") == "copy the archive to local storage before extracting", f"{protocol} archive on the share: {j.get('error')}")
        s, j = call("/api/fs/archive/prepare", {"src": "/data/x.zip", "dst": remote + "/x", "password": "", "threads": "0", "nice": "0", "cleanupPartial": "1"})
        check(s == 400 and j.get("error") == "extract to local storage, then copy the completed folder", f"{protocol} extract onto the share: {j.get('error')}")

    # Packages on saved connections, only when asked for.
    call("/api/fs/net/save", {"protocol": "ftp", "server": "127.0.0.1:1", "base": "/", "label": "off"})

    def packages():
        end = time.monotonic() + 60
        while time.monotonic() < end:
            j = call("/api/packages/list")[1]
            if not j["scanning"]:
                return j
            time.sleep(0.1)
        raise TimeoutError("Package scan did not finish")

    def package_action(name):
        request = urllib.request.Request(BASE + "/api/packages/" + name, data=b"", headers={"X-BFpilot-Action": "extras"})
        try:
            with urllib.request.urlopen(request, timeout=5) as response:
                return response.status
        except urllib.error.HTTPError as e:
            return e.code

    # Hold a real directory response so the first scan cannot finish before Cancel.
    allow_listing.clear()
    try:
        check(package_action("scan-network") == 200 and listing_requested.wait(5), "first scan reaches WebDAV")
        check(package_action("scan-network") == 409, "second network scan refused while busy")
        check(package_action("cancel") == 200, "cancel first scan")
    finally:
        allow_listing.set()
    for _ in range(2):
        cancelled = packages()
        check(cancelled["note"] == "Scan cancelled" and not cancelled["scanned_at"] and not cancelled["packages"],
              "polling leaves the cancelled first scan stopped")
    call("/api/packages/list", refresh=1)
    before = packages()
    check(not any(p.get("place") for p in before["packages"]), "network packages are not looked for by themselves")
    s = package_action("scan-network")
    after = packages()
    found = sorted((p["place"], "/".join(p["path"].split("/")[3:]), p["title_id"]) for p in after["packages"] if p.get("place"))
    title = next(p["title_id"] for p in before["packages"] if p["path"].endswith("Fixture Data Game.pkg"))
    check(s == 200 and found == sorted((place, name, title) for place in ("ftp", "webdav")
                                       for name in ("Top.pkg", "PKG/a/Deep.pkg")), f"packages on FTP and WebDAV {found}")
    check(after["note"] == "Could not read: off", f"a connection that is off is named: {after['note']}")
    local = {p["path"] for p in before["packages"]}
    check(local <= {p["path"] for p in after["packages"]}, "packages on drives stay listed")
    call("/api/packages/list", refresh=1)
    again = packages()
    check(sum(1 for p in again["packages"] if p.get("place")) == 4, "a drive scan keeps the network packages")

    raw = open(big, "rb").read()
    s, j = call("/api/fs/upload", raw, path="/data/up", filename="up.bin")
    check(s == 200 and digest(f"{fix}/data/up/up.bin") == want,
          f"upload is exact: {j.get('averageMBps')} MB/s {s} {j.get('error')}")
    c = http.client.HTTPConnection("127.0.0.1", 5905)
    c.putrequest("POST", "/api/fs/upload?path=/data/up&filename=broken.bin")
    c.putheader("Content-Length", str(len(raw)))
    c.endheaders()
    c.send(raw[:100 << 20])
    c.close()
    time.sleep(1.5)
    names = [f for _, _, fs in os.walk(f"{fix}/data/up") for f in fs]
    check(names == ["up.bin"], f"a broken upload leaves nothing {names}")
    check(not call("/api/fs/job/status")[1]["busy"], "no job stays busy after it")
finally:
    if link:
        subprocess.run(["tc", "qdisc", "del", "dev", "lo", "root"])
    server.terminate()
    ftp.kill()
    server.wait(timeout=10)
    log = open(os.path.join(root, "server.log"), errors="replace").read()
    for line in [l for l in log.splitlines() if "ERROR: " in l or "runtime error" in l][:5]:
        check(False, line)
    if failures:
        print("\n".join(log.splitlines()[-15:]))
    shutil.rmtree(root)
print(f"network copy test failures={len(failures)}")
sys.exit(bool(failures))
