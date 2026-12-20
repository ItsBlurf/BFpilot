"""Loopback fixture only. Check restart, source mismatch, and full readback."""
import hashlib
import http.client
import json
import os
from pathlib import Path
import sys
import time
import urllib.parse as url

root = Path(sys.argv[1]) / "data"
dest = root / "resume.bin"
host = "127.0.0.1"
size = 64 << 20
cut = (3 << 20) + 13
block = os.urandom(1 << 20)
body = block * 64
prefix = body[:cut]
stamp = hashlib.sha256(prefix).hexdigest()


def call(path, data=None, declared=None):
    conn = http.client.HTTPConnection(host, 5905, timeout=40)
    try:
        headers = {"Content-Length": str(declared)} if declared else {}
        conn.request("POST" if data is not None else "GET", path, data, headers)
        if declared:
            conn.sock.shutdown(1)
        response = conn.getresponse()
        return response.status, json.loads(response.read())
    finally:
        conn.close()


def upload(n, data, declared=None, **extra):
    urlargs = dict(path="/data", filename=dest.name, overwrite="1",
                   uploadId=f"{n:032x}", partial="keep")
    return call("/api/fs/upload?" + url.urlencode(dict(urlargs, **extra)), data, declared)


def partial(n, **extra):
    dest.write_bytes(b"original")
    try:
        upload(n, prefix, size, **extra)
    except (http.client.RemoteDisconnected, ConnectionError):
        pass
    key = f"{n:032x}"
    for _ in range(100):
        s, j = call("/api/fs/upload/status?uploadId=" + key)
        if s == 200 and j["state"] == "failed":
            break
        time.sleep(.05)
    assert j["state"] == "failed" and j["size"] == size and j.get("path"), j
    part = root / j["path"][len("/data/"):]
    assert part.read_bytes() == prefix and dest.read_bytes() == b"original"
    return key, part


key, path = partial(101)
try:
    assert upload(102, body[cut:], previous=key, prefix="0"*64)[0] == 409
except (http.client.RemoteDisconnected, ConnectionError):
    # The server may reject the prefix before the OS has sent the full body.
    assert call("/api/fs/upload/status?uploadId=%032x" % 102)[1]["state"] == "failed"
assert dest.read_bytes() == b"original" and path.read_bytes() == prefix
s, result = upload(103, body[cut:], previous=key, prefix=stamp)
assert s == 200 and result["size"] == size and not path.exists(), result
assert dest.read_bytes() == body
print("PASS interrupted overwrite, failed prefix, non-aligned resume and byte equality")
key, path = partial(104)
assert upload(105, body, previous=key, partial="restart")[0] == 200
assert not path.exists() and dest.read_bytes() == body
print("PASS explicit restart and cleanup")
key, stale = partial(106)
new_key, path = partial(107, previous=key, partial="restart")
assert not stale.exists()
assert upload(108, body[cut:], previous=new_key, prefix=stamp)[0] == 200
assert not path.exists() and dest.read_bytes() == body
print("PASS interrupted restart saves a fresh prefix and resumes from it")


def concurrent_save(change):
    # Another client edits the destination while the POST is still streaming.
    original = b"original"
    newer = b"new data"
    if change == "appear":
        dest.unlink()
    else:
        dest.write_bytes(original)
    conn = http.client.HTTPConnection(host, 5905, timeout=10)
    try:
        query = url.urlencode(dict(path="/data", filename=dest.name, overwrite="1"))
        conn.putrequest("POST", "/api/fs/upload?" + query)
        conn.putheader("Content-Length", str(len(block) * 2))
        conn.endheaders()
        conn.send(block)
        for _ in range(100):
            status = call("/api/fs/job/status")[1]
            if status["busy"] and status["verb"] == "upload" and status["bytesWritten"]:
                break
            time.sleep(.01)
        else:
            raise AssertionError("upload did not start")
        if change == "replace":
            other = root / "other.bin"
            other.write_bytes(newer)
            other.replace(dest)
        elif change == "delete":
            dest.unlink()
        else:
            dest.write_bytes(newer)
            if change == "edit":
                # Keep the same inode and byte length, change the timestamp.
                os.utime(dest, (1000000000, 1000000000))
        conn.send(block)
        reply = conn.getresponse()
        assert reply.status == 409, (change, reply.status, reply.read())
        reply.read()
    finally:
        conn.close()
    if change == "delete":
        assert not dest.exists()
    else:
        assert dest.read_bytes() == newer


for change in ("replace", "appear", "edit", "delete"):
    concurrent_save(change)
dest.write_bytes(b"original")
status, _ = call("/api/fs/upload?path=/data&filename=resume.bin&overwrite=1", body)
assert status == 200 and dest.read_bytes() == body
print("PASS concurrent replacement, creation, edit and deletion preserved, ordinary retry succeeds")


def download(headers):
    conn = http.client.HTTPConnection(host, 5905, timeout=20)
    try:
        conn.request("GET", "/fs/data/resume.bin?attachment=1", headers=headers)
        reply = conn.getresponse()
        assert reply.getheader("Content-Disposition") == "attachment"
        return reply.status, reply.getheader("ETag"), reply.read()
    finally:
        conn.close()


status, tag, first = download({"Range": "bytes=0-1023"})
assert status == 206 and first == body[:1024] and tag
assert download({"Range": "bytes=1024-", "If-Range": tag}) == (206, tag, body[1024:])
dest.unlink()
dest.write_bytes(b"replacement")
s, new_tag, content = download({"Range": "bytes=2-", "If-Range": tag})
assert s == 200 and content == b"replacement" and new_tag != tag
print("PASS browser range resume and changed resource restart")
dest.unlink()
