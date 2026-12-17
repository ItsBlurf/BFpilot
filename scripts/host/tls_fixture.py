#!/usr/bin/env python3
"""HTTPS fixture that imitates GitHub's API/download hosts and a payload catalog.

Usage: tls_fixture.py WORKDIR [PORT] [BADPORT]
Creates WORKDIR/ca.pem (trust this in tests via BFPILOT_TEST_CA) and serves:
  PORT    - certificate for the GitHub host names, signed by the test CA
  BADPORT - self-signed certificate (must be rejected)
Route clients there with BFPILOT_TEST_CONNECT_TO="::127.0.0.1:PORT" (any host).
State and counters: GET https://fixture.test/_state ; POST /_mode?name=... changes behavior.
Tests only.
"""
import base64
import hashlib
import json
import os
import ssl
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

HOSTS = ["api.github.com", "github.com", "objects.githubusercontent.com",
         "release-assets.githubusercontent.com", "raw.githubusercontent.com",
         "codeload.github.com", "itsplk.github.io", "catalog.example", "evil.example",
         "fixture.test", "avatars.githubusercontent.com"]
def real_png(rgb, size=16):
    """A small picture a browser can draw."""
    import struct
    import zlib
    rows = b"".join(b"\x00" + bytes(rgb) * size for _ in range(size))
    chunk = lambda tag, data: (struct.pack(">I", len(data)) + tag + data +
                               struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


# 1x1 GIF (one green pixel); the owner's name follows the end mark, which browsers ignore.
GIF = bytes.fromhex("47494638396101000100800000" "3fa06b" "000000" "21f90401000000002c00000000010001000002024401003b")
PICTURES = {"catalog": real_png((52, 160, 110)), "raw": real_png((70, 110, 200)), "avatar": GIF}

PAYLOADS = {
    "hello.elf": b"\x7fELF" + b"hello-payload" * 100,
    "tool.bin": b"BIN0" + bytes(range(256)) * 8,
    "big.elf": b"\x7fELF" + b"\x00" * (3 << 20),
    "bfpilot.elf": b"\x7fELF" + b"bfpilot" * 10,
}
# A repository that ships PS4 and PS5 builds of each file, as zftpd does.
MANY = [f"zftpd-{console}{kind}-v1.7.1.{ext}" for console in ("ps4", "ps5") for kind in ("", "-zhttp") for ext in ("bin", "elf")]
PAYLOADS.update({name: b"\x7fELF" + name.encode() * 20 for name in MANY})
SHA = {k: hashlib.sha256(v).hexdigest() for k, v in PAYLOADS.items()}
STATE = {"hits": {}, "mode": {}}
LOCK = threading.Lock()


def make_certs(work):
    ca_key, ca = f"{work}/ca.key", f"{work}/ca.pem"
    names = f"{work}/hosts.txt"  # a new host name needs new certificates
    if os.path.exists(ca) and os.path.exists(names) and open(names).read() == ",".join(HOSTS):
        return
    for old in ("ca.pem", "ca.key", "srv.pem", "srv.key", "bad.pem", "bad.key"):
        if os.path.exists(f"{work}/{old}"):
            os.remove(f"{work}/{old}")
    run = lambda *a: subprocess.run(a, check=True, capture_output=True)
    run("openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "3650",
        "-subj", "/CN=BFpilot Test CA", "-keyout", ca_key, "-out", ca,
        "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign")
    san = ",".join(f"DNS:{h}" for h in HOSTS)
    with open(f"{work}/ext.cnf", "w") as f:
        f.write(f"subjectAltName={san}\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n")
    run("openssl", "req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=api.github.com",
        "-keyout", f"{work}/srv.key", "-out", f"{work}/srv.csr")
    run("openssl", "x509", "-req", "-in", f"{work}/srv.csr", "-CA", ca, "-CAkey", ca_key,
        "-CAcreateserial", "-days", "3650", "-extfile", f"{work}/ext.cnf", "-out", f"{work}/srv.pem")
    run("openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "3650",
        "-subj", "/CN=api.github.com", "-addext", f"subjectAltName={san}",
        "-keyout", f"{work}/bad.key", "-out", f"{work}/bad.pem")
    with open(names, "w") as f:
        f.write(",".join(HOSTS))


def release(repo, tag, assets, published="2026-12-01T10:00:00Z", body="Notes"):
    owner_repo = repo
    out = []
    for i, name in enumerate(assets):
        out.append({
            "name": name, "size": len(PAYLOADS[name]),
            "url": f"https://api.github.com/repos/{owner_repo}/releases/assets/{1000 + list(PAYLOADS).index(name)}",
            "browser_download_url": f"https://github.com/{owner_repo}/releases/download/{tag}/{name}",
            "digest": f"sha256:{SHA[name]}",
        })
    out.append({"name": "source.zip", "size": 10, "url": "", "digest": None,
                "browser_download_url": f"https://github.com/{owner_repo}/archive/{tag}.zip"})
    return {"tag_name": tag, "name": f"Release {tag}", "published_at": published, "body": body,
            "assets": out}


def catalog():
    return {"name": "Fixture catalog", "icons_url": "icons.json",  # relative, as PLK's mirror writes it
            "payloads": [
                {"id": "hello", "name": "Hello", "filename": "hello.elf", "version": "1.2.0",
                 "url": "https://catalog.example/files/hello.elf", "checksum": SHA["hello.elf"],
                 "category": "Tools", "author": "Fixture", "description": "Says hello",
                 "icon_key": "hello", "last_update": "2026-12-01",
                 "source": "https://github.com/Fixture/Payloads/releases"},
                {"id": "tool", "name": "Tool", "filename": "tool.bin", "version": "v2.0-beta",
                 "url": "https://catalog.example/files/tool.bin", "category": "Tools"},
                {"id": "badsum", "name": "Bad checksum", "filename": "hello.elf", "version": "1",
                 "url": "https://catalog.example/files/hello.elf", "checksum": "0" * 64},
                {"id": "insecure", "name": "Plain HTTP", "filename": "x.elf", "version": "1",
                 "url": "http://catalog.example/files/hello.elf"},
                {"name": "missing url", "filename": "y.elf"},
            ]}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def send(self, code, body: object = b"", ctype="application/json", headers=None):
        if isinstance(body, (dict, list)):
            body = json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def do_POST(self):
        u = urlparse(self.path)
        if u.path == "/_mode":
            q = parse_qs(u.query)
            with LOCK:
                STATE["mode"] = {k: v[0] for k, v in q.items()}
            return self.send(200, {"ok": True})
        self.send(404, {"message": "Not Found"})

    def do_GET(self):
        host = (self.headers.get("Host") or "").split(":")[0]
        u = urlparse(self.path)
        key = f"{host}{u.path}"
        with LOCK:
            STATE["hits"][key] = STATE["hits"].get(key, 0) + 1
            mode = dict(STATE["mode"])
        if u.path == "/_state":
            return self.send(200, STATE)
        if u.path == "/_mode":
            with LOCK:
                STATE["mode"] = {k: v[0] for k, v in parse_qs(u.query).items()}
            return self.send(200, {"ok": True})
        rl = {"X-RateLimit-Remaining": "59", "X-RateLimit-Reset": str(int(time.time()) + 3600)}
        if host == "api.github.com":
            if mode.get("ratelimit"):
                return self.send(403, {"message": "API rate limit exceeded"},
                                 headers={"X-RateLimit-Remaining": "0",
                                          "X-RateLimit-Reset": str(int(time.time()) + 600)})
            parts = u.path.strip("/").split("/")
            if len(parts) == 4 and parts[0] == "repos" and parts[3] == "releases":
                repo = f"{parts[1]}/{parts[2]}"
                if repo.lower() == "fixture/payloads":
                    rels = [release(repo, "v1.1.0", ["hello.elf", "tool.bin"]),
                            release(repo, "v1.0.0", ["hello.elf"], "2026-11-01T10:00:00Z")]
                    if mode.get("newtag"):
                        rels.insert(0, release(repo, mode["newtag"], ["hello.elf"],
                                               "2026-12-10T10:00:00Z"))
                    return self.send(200, rels, headers=rl)
                if repo.lower() == "fixture/metadata":
                    valid = release(repo, "v1", ["hello.elf", "tool.bin"])
                    valid["assets"][0]["digest"] = None
                    del valid["assets"][1]["digest"]
                    invalid = release(repo, "v2", [])
                    for value in ("sha256:" + "a" * 90, "sha256:abc", "", 123, "other:bad"):
                        invalid["assets"].append(dict(valid["assets"][0], digest=value))
                    return self.send(200, [release(repo, "v" * 96, ["hello.elf"]), invalid, valid], headers=rl)
                if repo.lower() == "fixture/manyfiles":
                    return self.send(200, [release(repo, tag, MANY, f"2026-11-{day}T10:00:00Z")
                                           for tag, day in (("v1.7.1", 27), ("v1.7.0", 20), ("v1.6.0", 10))], headers=rl)
                if repo.lower() == "fixture/big":
                    return self.send(200, [release(repo, "v1", ["big.elf"])], headers=rl)
                if repo.lower() == "fixture/bfpilot":
                    return self.send(200, [release(repo, "v9", ["bfpilot.elf", "hello.elf"])], headers=rl)
                if repo.lower() == "fixture/garbage":
                    return self.send(200, b"[{\"tag_name\": ", headers=rl)
                if repo.lower() == "fixture/empty":
                    return self.send(200, [], headers=rl)
                return self.send(404, {"message": "Not Found"}, headers=rl)
            if len(parts) == 6 and parts[3] == "releases" and parts[4] == "assets":
                idx = int(parts[5]) - 1000
                names = list(PAYLOADS)
                name = names[idx] if 0 <= idx < len(names) else None
                if not name or "octet-stream" not in (self.headers.get("Accept") or ""):
                    return self.send(404, {"message": "Not Found"})
                if mode.get("evilredirect"):
                    return self.send(302, b"", headers={"Location": f"https://evil.example/{name}"})
                if mode.get("httpredirect"):
                    return self.send(302, b"", headers={"Location": f"http://objects.githubusercontent.com/{name}"})
                return self.send(302, b"", headers={
                    "Location": f"https://objects.githubusercontent.com/blob/{name}"})
            return self.send(404, {"message": "Not Found"}, headers=rl)
        if host == "github.com" and u.path.count("/") == 1 and u.path.endswith(".png"):
            owner = u.path[1:-4]  # profile picture: github.com/OWNER.png
            if owner == "nobody" or mode.get("noavatar"):
                return self.send(404, b"no", "text/plain")
            return self.send(302, b"", headers={
                "Location": f"https://avatars.githubusercontent.com/u/42?s=128&o={owner}"})
        if host == "avatars.githubusercontent.com":
            owner = parse_qs(u.query).get("o", [""])[0]
            return self.send(200, GIF + b"avatar-" + owner.encode(), "image/gif")
        if host == "raw.githubusercontent.com":
            if mode.get("rawdown"):  # no answer at all
                self.close_connection = True
                return
            parts = u.path.strip("/").split("/", 3)
            repo = "/".join(parts[:2]).lower()
            if repo == "fixture/withicon" and parts[3:] == ["sce_sys/icon0.png"]:
                return self.send(200, PICTURES["raw"], "image/png")
            if repo == "fixture/textonly" and parts[3:] == ["sce_sys/icon0.png"]:
                return self.send(200, b"<html>not a picture</html>", "text/html")
            return self.send(404, b"404: Not Found", "text/plain")
        if host == "github.com":
            name = u.path.rsplit("/", 1)[-1]
            if mode.get("evilredirect"):
                return self.send(302, b"", headers={"Location": f"https://evil.example/{name}"})
            if mode.get("httpredirect"):
                return self.send(302, b"", headers={"Location": f"http://objects.githubusercontent.com/{name}"})
            if mode.get("longredirect"):
                return self.send(302, headers={"Location": f"https://objects.githubusercontent.com/blob/{name}?" + "x" * 2100})
            if mode.get("loop"):
                return self.send(302, b"", headers={"Location": f"https://github.com/{u.path}"})
            return self.send(302, b"redirect body", headers={
                "Location": f"https://objects.githubusercontent.com/blob/{name}"})
        if host in ("objects.githubusercontent.com", "release-assets.githubusercontent.com",
                    "evil.example"):
            name = u.path.rsplit("/", 1)[-1]
            data = PAYLOADS.get(name)
            if data is None:
                return self.send(404, b"no", "text/plain")
            if mode.get("empty"):
                return self.send(200, b"")
            if mode.get("partial"):
                return self.send(206, data[:5], "application/octet-stream",
                                 {"Content-Range": f"bytes 0-4/{len(data)}"})
            if mode.get("pause"):
                time.sleep(0.5)
            if mode.get("corrupt"):
                data = data[:-1] + b"X"
            if mode.get("truncate"):
                self.send_response(200)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data[: len(data) // 2])
                self.wfile.flush()
                self.close_connection = True
                return
            if mode.get("slow"):
                self.send_response(200)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                for i in range(0, len(data), 4096):
                    self.wfile.write(data[i:i + 4096])
                    self.wfile.flush()
                    time.sleep(0.05)
                return
            return self.send(200, data, "application/octet-stream")
        if host in ("catalog.example", "itsplk.github.io"):
            if u.path in ("/payloads_v2.json", "/ps5-payloads-mirror/payloads_v2.json"):
                if mode.get("catalog") == "garbage":
                    return self.send(200, b"{\"payloads\": [")
                if mode.get("catalog") == "huge":
                    return self.send(200, b"[" + b"{}," * (6 << 20) + b"{}]")
                return self.send(200, catalog())
            if u.path == "/array.json":
                return self.send(200, catalog()["payloads"][:2])
            if u.path in ("/icons.json", "/ps5-payloads-mirror/icons.json"):
                return self.send(200, {"icons": {
                    "hello": "data:image/png;base64," + base64.b64encode(PICTURES["catalog"]).decode()}})
            if u.path.startswith("/files/"):
                name = u.path.rsplit("/", 1)[-1]
                if name in PAYLOADS:
                    if mode.get("empty") or mode.get("partial"):
                        return self.send(302, b"redirect body", headers={
                            "Location": f"https://objects.githubusercontent.com/blob/{name}"})
                    return self.send(200, PAYLOADS[name], "application/octet-stream")
            return self.send(404, b"no", "text/plain")
        self.send(404, b"unknown host", "text/plain")


def serve(port, cert, key):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    httpd = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)
    httpd.serve_forever()


def main():
    work = sys.argv[1]
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 18443
    bad = int(sys.argv[3]) if len(sys.argv) > 3 else 18444
    os.makedirs(work, exist_ok=True)
    make_certs(work)
    with open(f"{work}/payloads.json", "w") as f:
        json.dump({"sha256": SHA, "pictures": {k: base64.b64encode(v).decode() for k, v in PICTURES.items()}}, f)
    threading.Thread(target=serve, args=(bad, f"{work}/bad.pem", f"{work}/bad.key"),
                     daemon=True).start()
    print(f"tls fixture on {port} (bad cert {bad})", flush=True)
    serve(port, f"{work}/srv.pem", f"{work}/srv.key")


if __name__ == "__main__":
    main()
