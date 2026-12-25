#!/usr/bin/env python3
"""Host test for transfers to a WebDAV server that asks for a login.

A small WebDAV server with Basic or Digest login, strong ETags and locks runs on
loopback. "eager" servers say "100 Continue" before they check the login, "write"
servers let everyone read and ask for the login only when something is changed.
Usage (root, WSL): test_webdav_login.py BIN REPO
"""
import base64
import hashlib
import http.server
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import uuid
from email.utils import formatdate

BASE, USER, PASSWORD = "http://127.0.0.1:5905", "tester", "only-for-this-test"
XML = '<?xml version="1.0" encoding="utf-8"?>'
failures = []


def md5(text):
    return hashlib.md5(text.encode()).hexdigest()


class Dav(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    root, digest, eager, write = "", False, False, False
    locks, mutex, nonces = {}, threading.RLock(), set()

    def log_message(self, *a):
        pass

    def handle(self):
        try:
            super().handle()
        except ConnectionError:
            pass

    def handle_expect_100(self):
        if self.eager or self.allowed():
            return super().handle_expect_100()
        self.refuse()
        return False

    def allowed(self):
        if self.write and self.command in ("PROPFIND", "GET", "HEAD"):
            return True
        given = self.headers.get("Authorization") or ""
        if not self.digest:
            return given == "Basic " + base64.b64encode(f"{USER}:{PASSWORD}".encode()).decode()
        f = {k: a or b for k, a, b in re.findall(r'(\w+)=(?:"([^"]*)"|([^\s,]*))', given)}
        if not given.startswith("Digest ") or f.get("nonce") not in self.nonces:
            return False
        return f["response"] == md5(":".join((md5(f"{USER}:test:{PASSWORD}"), f["nonce"], f["nc"], f["cnonce"],
                                              f["qop"], md5(f"{self.command}:{f['uri']}"))))

    def refuse(self):
        self.close_connection = True
        challenge = 'Basic realm="test"'
        if self.digest:
            nonce = uuid.uuid4().hex
            self.nonces.add(nonce)
            challenge = f'Digest realm="test", qop="auth", nonce="{nonce}"'
        self.reply(401, WWW_Authenticate=challenge)

    def reply(self, code, data=b"", **headers):
        self.send_response(code)
        for k, v in headers.items():
            self.send_header(k.replace("_", "-"), v)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def body(self):
        return self.rfile.read(int(self.headers.get("Content-Length") or 0))

    def local(self, url):
        path = os.path.normpath("/" + urllib.parse.unquote(urllib.parse.urlsplit(url).path).lstrip("/"))
        return self.root + path.rstrip("/"), path

    def etag(self, path):
        s = os.stat(path)
        return f'"{s.st_ino:x}-{s.st_size:x}-{s.st_mtime_ns:x}"'

    def matches(self, path):
        want = self.headers.get("If-Match")
        return (not (self.headers.get("If-None-Match") == "*" and os.path.exists(path)) and
                (not want or os.path.isfile(path) and want == self.etag(path)))

    def unlocked(self, *paths):
        given = re.findall(r"\(<([^>]+)>\)", self.headers.get("If") or "")
        return all(t in given for l, t in self.locks.items() for p in paths if p == l or p.startswith(l + "/"))

    def do_PROPFIND(self):
        self.body()
        path, url = self.local(self.path)
        if not os.path.exists(path):
            return self.reply(404)
        items = [(path, url)]
        if os.path.isdir(path) and self.headers.get("Depth") != "0":
            items += [(f"{path}/{n}", f"{url.rstrip('/')}/{n}") for n in sorted(os.listdir(path))]
        text = XML + '<D:multistatus xmlns:D="DAV:">'
        for file, name in items:
            folder, s = os.path.isdir(file), os.stat(file)
            text += (f"<D:response><D:href>{urllib.parse.quote(name)}</D:href><D:propstat><D:prop><D:resourcetype>"
                     f"{'<D:collection/>' if folder else ''}</D:resourcetype>"
                     f"<D:getlastmodified>{formatdate(s.st_mtime, usegmt=True)}</D:getlastmodified>" +
                     ("" if folder else f"<D:getcontentlength>{s.st_size}</D:getcontentlength>"
                      f"<D:getetag>{self.etag(file)}</D:getetag>") +
                     "</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>")
        self.reply(207, (text + "</D:multistatus>").encode(), Content_Type="application/xml")

    def do_GET(self):
        path, _ = self.local(self.path)
        if not os.path.isfile(path) or not self.matches(path):
            return self.reply(412 if os.path.isfile(path) else 404)
        data, headers, code = open(path, "rb").read(), {"ETag": self.etag(path)}, 200
        wanted = re.fullmatch(r"bytes=(\d+)-(\d*)", self.headers.get("Range") or "")
        if wanted:
            first, last = int(wanted[1]), min(int(wanted[2] or len(data)), len(data) - 1)
            headers["Content_Range"], code = f"bytes {first}-{last}/{len(data)}", 206
            data = data[first:last + 1]
        self.reply(code, data, Last_Modified=formatdate(os.stat(path).st_mtime, usegmt=True), **headers)

    def do_PUT(self):
        path, url = self.local(self.path)
        data = self.body()
        with self.mutex:
            if not self.unlocked(url) or not self.matches(path):
                return self.reply(412)
            new = not os.path.exists(path)
            open(path, "wb").write(data)
        self.reply(201 if new else 204, ETag=self.etag(path))

    def do_MKCOL(self):
        self.body()
        path, _ = self.local(self.path)
        if os.path.exists(path):
            return self.reply(405)
        os.mkdir(path)
        self.reply(201)

    def do_DELETE(self):
        self.body()
        path, url = self.local(self.path)
        with self.mutex:
            if not os.path.exists(path):
                return self.reply(404)
            if not self.unlocked(url) or not self.matches(path):
                return self.reply(412)
            shutil.rmtree(path) if os.path.isdir(path) else os.unlink(path)
            self.locks.pop(url, None)
        self.reply(204)

    def do_MOVE(self):
        self.body()
        (path, url), (target, to) = self.local(self.path), self.local(self.headers["Destination"])
        with self.mutex:
            there = os.path.exists(target)
            if not self.unlocked(url, to) or not self.matches(path) or there and self.headers.get("Overwrite") == "F":
                return self.reply(412)
            os.rename(path, target)
        self.reply(204 if there else 201)

    def do_LOCK(self):
        self.body()
        _, url = self.local(self.path)
        with self.mutex:
            token = self.locks.setdefault(url, "urn:uuid:" + str(uuid.uuid4()))
        self.reply(200, (XML + '<D:prop xmlns:D="DAV:"><D:lockdiscovery><D:activelock><D:locktype><D:write/></D:locktype>'
                         "<D:lockscope><D:exclusive/></D:lockscope><D:depth>infinity</D:depth><D:timeout>Second-600"
                         f"</D:timeout><D:locktoken><D:href>{token}</D:href></D:locktoken></D:activelock>"
                         "</D:lockdiscovery></D:prop>").encode(), Lock_Token=f"<{token}>", Content_Type="application/xml")

    def do_UNLOCK(self):
        self.body()
        self.locks.pop(self.local(self.path)[1], None)
        self.reply(204)


def guarded(method):
    def run(self):
        if self.allowed():
            return method(self)
        self.refuse()
    return run


for verb in ("PROPFIND", "GET", "PUT", "MKCOL", "DELETE", "MOVE", "LOCK", "UNLOCK"):
    setattr(Dav, "do_" + verb, guarded(getattr(Dav, "do_" + verb)))
Dav.do_HEAD = Dav.do_GET


def check(ok, label):
    print(("ok   " if ok else "FAIL ") + label, flush=True)
    if not ok:
        failures.append(label)


def call(route, data=None, **args):
    url = BASE + route + ("?" + urllib.parse.urlencode(args) if args else "")
    if isinstance(data, dict):
        data = urllib.parse.urlencode(data).encode()
    try:
        with urllib.request.urlopen(urllib.request.Request(url, data=data), timeout=60) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def transfer(verb, src, dst):
    s, j = call("/api/fs/" + verb, {"src": src, "dst": dst, "overwrite": "0"})
    while s == 200:
        j = call("/api/fs/job/status")[1]
        if not j["busy"]:
            break
        time.sleep(0.05)
    return j.get("error") or ""


def tree(folder):
    return {os.path.relpath(os.path.join(d, f), folder): open(os.path.join(d, f), "rb").read()
            for d, _, fs in os.walk(folder) for f in fs}


BIN, REPO = sys.argv[1:3]
root = tempfile.mkdtemp(prefix="bf-dav-", dir="/tmp")
fix = os.path.join(root, "fix")
subprocess.run([sys.executable, f"{REPO}/scripts/host/make_fixture.py", fix], check=True, stdout=subprocess.DEVNULL)
os.makedirs(f"{fix}/data/set/sub")
files = {"small.txt": b"small", "sub/Übersicht é.txt": b"text\r\n", "empty.bin": b"", "large.bin": os.urandom(9_000_001)}
for name, data in files.items():
    open(f"{fix}/data/set/{name}", "wb").write(data)
server = subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", BIN, fix, os.path.join(root, "server.log")])
try:
    for _ in range(50):
        try:
            call("/api/status")
            break
        except OSError:
            time.sleep(0.2)
    for port, label in enumerate(("Basic", "Basic, eager", "Basic, write", "Digest", "Digest, eager", "Digest, write"), 8089):
        share = os.path.join(root, str(port))
        os.makedirs(share)
        handler = type("Server", (Dav,), {"root": share, "digest": "Digest" in label, "eager": "eager" in label,
                                          "write": "write" in label, "locks": {}, "nonces": set()})
        web = http.server.ThreadingHTTPServer(("127.0.0.1", port), handler)
        threading.Thread(target=web.serve_forever, daemon=True).start()
        record = {"protocol": "webdav", "server": f"127.0.0.1:{port}", "base": "/", "label": label, "user": USER}
        s, j = call("/api/fs/net/save", dict(record, password="wrong"))
        s, j = call("/api/fs/list", path=j["path"])
        if not handler.write:
            check(s == 403 and "password" in j["error"], f"{label}: a wrong password is explained: {j.get('error')}")
        s, j = call("/api/fs/net/save", dict(record, password=PASSWORD))
        remote = j["path"]
        for name in ("small.txt", "empty.bin", "large.bin"):
            error = transfer("copy", "/data/set/" + name, remote)
            check(not error and tree(share).get(name) == files[name], f"{label}: {name} is exact on the server {error}")
        call("/api/fs/mkdir", path=remote + "/in")
        error = transfer("copy", "/data/set", remote + "/in")
        check(not error and tree(share + "/in/set") == files, f"{label}: a folder is exact on the server {error}")
        s, j = call("/api/fs/upload", files["large.bin"][:70000], path=remote + "/in", filename="up.bin")
        check(s == 200 and tree(share).get("in/up.bin") == files["large.bin"][:70000], f"{label}: upload {s} {j.get('error')}")
        os.makedirs(f"{fix}/data/back-{port}")
        error = transfer("move", remote + "/in/up.bin", f"/data/back-{port}")
        check(not error and tree(f"{fix}/data/back-{port}") == {"up.bin": files["large.bin"][:70000]} and
              "in/up.bin" not in tree(share), f"{label}: move back {error}")
        web.shutdown()
finally:
    server.terminate()
    server.wait(timeout=10)
    for line in [l for l in open(os.path.join(root, "server.log"), errors="replace") if "ERROR: " in l or "runtime error" in l][:5]:
        check(False, line.strip())
    shutil.rmtree(root)
print(f"WebDAV login test failures={len(failures)}")
sys.exit(bool(failures))
