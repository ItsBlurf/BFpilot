"""Exercise the Linux permission endpoint and verify local disk modes directly."""

import json
from pathlib import Path
import stat
import sys
import tempfile
from urllib.error import HTTPError
from urllib.parse import urlencode
from urllib.request import urlopen

base = "http://127.0.0.1:" + str(int(sys.argv[2]) if len(sys.argv) > 2 else 5905)
with urlopen(base + "/api/status", timeout=10) as response:
    if not __debug__ or not json.load(response)["version"].endswith("-host"):
        sys.exit("Disposable host fixture required")


def mode(path):
    return stat.S_IMODE(path.lstat().st_mode)


with tempfile.TemporaryDirectory(
    prefix="permissions-", dir=Path(sys.argv[1]) / "data"
) as test:
    root = Path(test)
    tree = root / "Tree + #1 %"
    folder = tree / "A" / "B" / "C"
    folder.mkdir(parents=True)
    files = [folder / ("file-%d.txt" % i) for i in range(40)]
    for leaf in files:
        leaf.write_bytes(b"payload")
        leaf.chmod(0o600)
    outside = root / "outside"
    outside.mkdir()
    control = outside / "control.txt"
    control.write_bytes(b"unchanged")
    control.chmod(0o600)
    (tree / "alias").symlink_to(outside)
    (tree / "shortcut").symlink_to(control)
    (tree / "dangling").symlink_to(root / "nowhere")

    def change(path, bits, recursive, post=True, status=200):
        fields = urlencode(
            dict(
                path="/data/" + root.name + "/" + str(path.relative_to(root)),
                mode=bits,
                recursive=recursive,
            )
        )
        try:
            resp = urlopen(
                base + "/api/fs/chmod" + ("" if post else "?" + fields),
                data=fields.encode() if post else None,
                timeout=10,
            )
        except HTTPError as exc:
            resp = exc
        with resp:
            result = json.load(resp)
            assert resp.status == status, (resp.status, result)
            assert result["ok"] == (status == 200)
            return result

    for post in (True, False):
        for flag in ("false", "0"):
            assert change(tree, "777", flag, post)["verified"] == 1
            assert all(mode(p) == 0o600 for p in files)
        for bits in ("78", "0188", "00000", "644a"):
            change(tree, bits, "1", post, 400)
        change(tree, "777", "maybe", post, 400)
        assert all(mode(p) == 0o600 for p in files)
        for bits in ("0750", "777", "0700"):
            result = change(tree, bits, "true", post)
            assert result["verified"] == 44 and result["skipped"] == 3, result
            assert all(
                mode(p) == int(bits, 8)
                for p in files + [tree, tree / "A", folder.parent, folder]
            )
            assert mode(control) == 0o600 and control.read_bytes() == b"unchanged"
            assert all(p.read_bytes() == b"payload" for p in files)
        change(tree / "alias" / control.name, "777", "0", post, 500)
        change(tree / "shortcut", "777", "0", post, 500)
        assert mode(control) == 0o600
        for leaf in files:
            leaf.chmod(0o600)
        print(
            "PASS",
            "POST" if post else "GET",
            "true/false, invalid flags and modes, 44 entries and three skipped links",
        )
