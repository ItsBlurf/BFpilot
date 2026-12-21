"""Regression checks for stale selections, overlapping clients and drive moves.
Run only through run_extras_suite.sh with the mounted disposable fixture.
"""

import json
import os
import sys
import time
from pathlib import Path
from urllib import error, parse, request

base = "http://127.0.0.1:5905"
fixture = Path(sys.argv[1]).resolve()
assert fixture.name == "fix" and fixture.parent.name.startswith("bfextras.")
assert json.load(request.urlopen(base + "/api/status", timeout=5))["version"].endswith(
    "-host"
)
src = fixture / "data/changes"
dst = fixture / "data/plan-small/changes"
assert src.parent.stat().st_dev != dst.parent.stat().st_dev
src.mkdir()
dst.mkdir()


def path(item):
    return "/" + str(item.relative_to(fixture))


def call(action, body=None, **query):
    if isinstance(body, (dict, list)):
        body = parse.urlencode(body).encode()
    route = base + "/api/fs/" + action + "?" + parse.urlencode(query)
    req = request.Request(route, data=body, headers={"X-BFpilot-Action": "page"})
    try:
        with request.urlopen(req, timeout=15) as response:
            return response.status, json.load(response)
    except error.HTTPError as exc:
        return exc.code, json.load(exc)


def wait(receipt, callback=None):
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        status, job = call("job/status")
        assert status == 200 and job["jobId"] == receipt["jobId"]
        if not job["busy"]:
            return job
        if callback:
            callback(job)
        time.sleep(0.001)
    raise TimeoutError(receipt)


def transfer(item, verb="move", callback=None):
    code, receipt = call(verb, dict(src=path(item), dst=path(dst), overwrite=1))
    assert code == 200, receipt
    return wait(receipt, callback)


original = src / "note.txt"
original.write_bytes(b"old")
entry = call("list", path=path(src))[1]["entries"][0]
original.rename(src / "saved")
original.mkdir()
child = original / "nested"
child.write_bytes(b"protected")
for action, body in [
    ("delete", dict(path=path(original), recursive=1, expected=entry["stamp"])),
    ("batch", dict(verb="delete", path=path(original), expected=entry["stamp"])),
]:
    assert call(action, body)[0] == 409
    assert child.read_bytes() == b"protected"
original_mode = child.stat().st_mode
assert (
    call(
        "chmod",
        dict(path=path(original), mode="0777", recursive=1, expected=entry["stamp"]),
    )[0]
    == 409
)
assert child.stat().st_mode == original_mode
assert call("delete", dict(path=path(original), recursive=0))[0] == 400
assert call("rename", src=path(child), dst=path(src / "different"))[0] == 400
assert call("copy", dict(src=path(original), dst=path(original / "new")))[0] in (
    200,
    400,
)
while call("job/status")[1]["busy"]:
    time.sleep(0.01)
assert not (original / "new").exists()
version = call("upload/check", dict(path=path(child)))[1]["existing"][0]["stamp"]
child.write_bytes(b"new owner data")
assert (
    call(
        "upload",
        b"older",
        path=path(original),
        filename="nested",
        overwrite=1,
        expected=version,
    )[0]
    == 409
)
assert child.read_bytes() == b"new owner data"
print("PASS stale single and batch actions, upload approval and rename scope")

previous = 0
for verb in ("copy", "move", "delete"):
    parent = src / verb
    parent.mkdir()
    kid = parent / "child"
    kid.write_bytes(b"child")
    tail = src / ("tail-" + verb)
    tail.touch()
    fields = [
        ("verb", verb),
        ("dst", path(dst)),
        ("path", path(kid)),
        ("path", path(parent)),
        ("path", path(tail)),
    ]
    code, receipt = call("batch", fields)
    assert code == 200 and receipt["count"] == 2, receipt
    assert receipt["jobId"] != previous
    previous = receipt["jobId"]
    assert not wait(receipt)["error"]
    assert (dst / verb / "child").exists() == (verb != "delete")
    assert not (dst / "child").exists()
    assert tail.exists() == (verb == "copy")
print("PASS overlapping selections and job IDs")

for mode in (0o444, 0o600, 0o640, 0o700):
    for verb in ("copy", "move"):
        item = src / (verb + str(mode))
        item.write_bytes(b"x")
        item.chmod(mode)
        os.utime(item, ns=(1535922356123456000, 1535922356654321000))
        assert not transfer(item, verb)["error"]
        output = (dst / item.name).stat()
        assert output.st_mode & 0o777 == mode and output.st_mtime_ns == 1535922356654321000
links = src / "links"
links.mkdir()
(links / "a").write_bytes(b"linked")
os.link(links / "a", links / "b")
assert not transfer(links)["error"] and not links.exists()
assert all((dst / "links" / name).read_bytes() == b"linked" for name in ["a", "b"])
print("PASS metadata and hard-linked sources")

for case in ("changed", "added", "removed-after", "edited-after"):
    tree = src / case
    tree.mkdir()
    (tree / "inner").mkdir()
    (tree / "inner/item").write_bytes(b"original")
    output = dst / case / "inner/item"
    during_merge = case in ("changed", "added")
    if during_merge:
        output.parent.mkdir(parents=True)
        if case == "changed":
            output.write_bytes(b"old")
    for i in range(1300):
        (tree / str(i)).touch()
    edited = []

    def intervene(job):
        if edited or (job["doneFiles"] < 10 if during_merge else not output.exists()):
            return
        if case == "removed-after":
            output.unlink()
        else:
            output.write_bytes(b"newer")
        edited.append(True)

    result = transfer(tree, callback=intervene)
    assert edited and result["error"], (case, result)
    assert (tree / "inner/item").read_bytes() == b"original"
    assert (
        not output.exists()
        if case == "removed-after"
        else output.read_bytes() == b"newer"
    )
    print("PASS concurrent destination", case)
