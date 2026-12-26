#!/usr/bin/env python3
"""Host test for WebDAV servers that leave something out of a folder list.

Usage (root, no other needs): test_net_lists.py BIN REPO
"""
import http.server
import json
import os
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
from xml.sax.saxutils import escape

BIN, REPO = sys.argv[1:3]
BASE = "http://127.0.0.1:5905"
failures = []
root = tempfile.mkdtemp(prefix="bf-lists-", dir="/tmp")
share, fix = os.path.join(root, "share"), os.path.join(root, "fix")
lie = ""


def check(cond, label):
    print(("ok   " if cond else "FAIL ") + label, flush=True)
    if not cond:
        failures.append(label)


def call(route, data=None, **args):
    url = BASE + route + ("?" + urllib.parse.urlencode(args) if args else "")
    if data is not None:
        data = urllib.parse.urlencode(data).encode()
    try:
        with urllib.request.urlopen(urllib.request.Request(url, data=data), timeout=60) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def job(verb, src, dst):
    s, j = call("/api/fs/" + verb, {"src": src, "dst": dst, "overwrite": "0"})
    while s == 200:
        j = call("/api/fs/job/status")[1]
        if not j["busy"]:
            break
        time.sleep(0.02)
    return j.get("error")


class Dav(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def local(self, url=None):
        name = urllib.parse.unquote(urllib.parse.urlsplit(url or self.path).path).strip("/")
        return os.path.join(share, name) if name else share

    @staticmethod
    def etag(path):
        st = os.stat(path)
        return f'"{st.st_size:x}-{st.st_mtime_ns:x}"'

    def reply(self, code, body=b"", **headers):
        self.send_response(code)
        for key, value in headers.items():
            self.send_header(key.replace("_", "-"), value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def entry(self, url, path):
        st, folder = os.stat(path), os.path.isdir(path)
        hidden = os.path.basename(path) == "hidden.bin"
        href = escape(url) if lie in ("unescaped", "percent") else urllib.parse.quote(url)
        if hidden and lie == "slash in a name":
            href = href.replace("hidden", "hid%2Fden")
        if lie == "other address":
            href = href.replace("/games", "/Games")
        if hidden and lie == "status":
            return f"<D:response><D:href>{href}</D:href><D:status>HTTP/1.1 403 Forbidden</D:status></D:response>"
        code = "403 Forbidden" if hidden and lie == "forbidden" else "200 OK"
        props = "<D:resourcetype><D:collection/></D:resourcetype>" if folder else (
            f"<D:resourcetype/><D:getcontentlength>{st.st_size}</D:getcontentlength><D:getetag>{escape(self.etag(path))}</D:getetag>")
        return (f"<D:response><D:href>{href}</D:href><D:propstat><D:prop>{props}<D:getlastmodified>"
                f"{formatdate(st.st_mtime, usegmt=True)}</D:getlastmodified></D:prop>"
                f"<D:status>HTTP/1.1 {code}</D:status></D:propstat></D:response>")

    def do_PROPFIND(self):
        self.rfile.read(int(self.headers.get("Content-Length", 0)))
        path, here = self.local(), "/" + urllib.parse.unquote(self.path).strip("/")
        if not os.path.exists(path):
            return self.reply(404)
        items = [self.entry(here, path)]
        if os.path.isdir(path) and self.headers.get("Depth") != "0":
            names = sorted(os.listdir(path))
            cut = lie == "truncated" and len(names) > 2
            items += [self.entry(here.rstrip("/") + "/" + n, os.path.join(path, n)) for n in names[:2 if cut else None]]
            if cut:
                items.append(f"<D:response><D:href>{here}</D:href><D:status>HTTP/1.1 507 Insufficient Storage</D:status></D:response>")
        self.reply(207, ('<?xml version="1.0"?><D:multistatus xmlns:D="DAV:">' + "".join(items) + "</D:multistatus>").encode())

    def do_GET(self):
        path = self.local()
        if lie == "unavailable":
            return self.reply(503, b"busy")
        if self.headers.get("If-Match") not in (None, self.etag(path)):
            return self.reply(412)
        data, headers = open(path, "rb").read(), {"ETag": self.etag(path), "Last_Modified": formatdate(os.stat(path).st_mtime, usegmt=True)}
        if self.headers.get("Range"):
            a, b = self.headers["Range"].split("=")[1].split("-")
            a, b = int(a), min(int(b or len(data) - 1), len(data) - 1)
            return self.reply(206, data[a:b + 1], Content_Range=f"bytes {a}-{b}/{len(data)}", **headers)
        self.reply(200, data, **headers)

    do_HEAD = do_GET

    def do_MKCOL(self):
        os.mkdir(self.local())
        self.reply(201)

    def do_MOVE(self):
        os.rename(self.local(), self.local(self.headers["Destination"]))
        self.reply(201)

    def do_DELETE(self):
        path = self.local()
        shutil.rmtree(path) if os.path.isdir(path) else os.unlink(path)
        self.reply(204)

    def do_LOCK(self):
        self.rfile.read(int(self.headers.get("Content-Length", 0)))
        token = f"opaquelocktoken:{uuid.uuid4()}"
        self.reply(200, ('<?xml version="1.0"?><D:prop xmlns:D="DAV:"><D:lockdiscovery><D:activelock><D:lockscope><D:exclusive/>'
                         "</D:lockscope><D:locktype><D:write/></D:locktype><D:depth>infinity</D:depth><D:timeout>Second-600</D:timeout>"
                         f"<D:locktoken><D:href>{token}</D:href></D:locktoken></D:activelock></D:lockdiscovery></D:prop>").encode(),
                   Lock_Token=f"<{token}>")

    def do_UNLOCK(self):
        self.reply(204)


def fresh(percent=False):
    shutil.rmtree(share, ignore_errors=True)
    os.makedirs(os.path.join(share, "games/sub"))
    for name in ("a.bin", "hidden.bin", "part #1.bin", "z.bin", "sub/c.bin"):
        open(os.path.join(share, "games", name), "wb").write(name.encode() * 500)
    if percent:  # sent as it is, "%2F" reads as a slash
        open(os.path.join(share, "games", "AC%2FDC.mp3"), "wb").write(b"music")


def names(where):
    return sorted(f for _, _, fs in os.walk(where) for f in fs)


fresh()
everything = names(share)
subprocess.run([sys.executable, f"{REPO}/scripts/host/make_fixture.py", fix, "--all-features"], check=True, stdout=subprocess.DEVNULL)
web = http.server.ThreadingHTTPServer(("127.0.0.1", 8088), Dav)
threading.Thread(target=web.serve_forever, daemon=True).start()
server = subprocess.Popen(["bash", f"{REPO}/scripts/host/run_host.sh", BIN, fix, os.path.join(root, "server.log")])
try:
    for _ in range(50):
        try:
            call("/api/status")
            break
        except OSError:
            time.sleep(0.2)
    remote = call("/api/fs/net/save", {"protocol": "webdav", "server": "127.0.0.1:8088", "base": "/", "label": "t"})[1]["path"]
    for lie in ("", "forbidden", "status", "truncated", "unescaped", "slash in a name", "other address", "percent"):
        for verb in ("copy", "move"):
            fresh(lie == "percent")
            out = f"/data/{(lie or 'honest').replace(' ', '-')}-{verb}"
            os.makedirs(fix + out)
            error = job(verb, remote + "/games", out)
            here, there = names(fix + out), names(share)
            everything = names(share) if verb == "copy" else everything
            if lie:
                check(error and there == everything, f"{verb} from a {lie} list is refused, all originals stay: {error!r}")
            else:
                check(not error and here == everything and there == ([] if verb == "move" else everything), f"{verb} from a full list {error!r}")
    lie = ""
    fresh()
    open(os.path.join(share, "games", "back\\slash"), "w").write("x")
    s, j = call("/api/fs/list", path=remote + "/games")
    check(s == 200 and "a.bin" in [e["name"] for e in j["entries"]], f"one unusable name does not hide the folder {s} {j.get('error')}")
    lie = "unavailable"
    error = job("copy", remote + "/games/a.bin", "/data/busy")
    check(error and "changed" not in error, f"a busy server is not reported as a changed file: {error!r}")
finally:
    server.terminate()
    server.wait(timeout=10)
    log = open(os.path.join(root, "server.log"), errors="replace").read()
    for line in [l for l in log.splitlines() if "ERROR: " in l or "runtime error" in l][:5]:
        check(False, line)
    shutil.rmtree(root)
print(f"network list test failures={len(failures)}")
sys.exit(bool(failures))
