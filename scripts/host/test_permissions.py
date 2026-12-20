"""Local Linux permission walker tests. Run unprivileged to exercise EACCES."""
import ctypes as c
import errno
import os
from pathlib import Path
import stat
import subprocess
import tempfile

src = Path(__file__).resolve().parents[2] / "src"


class Totals(c.Structure):
    _fields_ = [("verified", c.c_ulonglong), ("skipped", c.c_ulonglong)]


def mode(path):
    return stat.S_IMODE(path.lstat().st_mode)


with tempfile.TemporaryDirectory() as temp:
    base = Path(temp)
    lib = base / "permissions.so"
    subprocess.run(["gcc", "-shared", "-fPIC", "-Wall", "-Wextra", "-Werror",
                    str(src / "tree_chmod.c"), str(src / "fs_at.c"), "-o", str(lib)], check=True)
    run = c.CDLL(str(lib)).bfpilot_chmod_checked
    callback = c.CFUNCTYPE(c.c_int, c.c_void_p)
    run.argtypes = [c.c_char_p, c.c_uint, c.c_int, c.c_void_p, c.c_void_p, c.POINTER(Totals)]

    def change(path, bits, recursive=True, expected=0, cancel=None):
        out = Totals()
        rc = run(os.fsencode(path), bits, recursive, cancel, None, c.byref(out))
        assert rc == expected, (path, oct(bits), rc, expected)
        return out

    tree = base / "tree"
    nested = tree / "a" / "b"
    nested.mkdir(parents=True)
    leaf = nested / "locked"
    leaf.write_bytes(b"content")
    leaf.chmod(0)
    nested.chmod(0)
    outside = base / "other"
    outside.mkdir()
    target = outside / "file"
    target.touch(mode=0o600)
    link = tree / "link"
    link.symlink_to(outside)
    (tree / "file-link").symlink_to(target)
    (tree / "dangling").symlink_to(base / "absent")
    out = change(tree, 0o777)
    assert (out.verified, out.skipped) == (4, 3)
    assert all(mode(p) == 0o777 for p in [tree, nested.parent, nested, leaf])
    assert leaf.read_bytes() == b"content" and mode(target) == 0o600
    print("PASS locked file and folder, link skips, counts, content, uid", os.getuid())
    change(link, 0o777, expected=-errno.ENOTSUP)
    change(link / "file", 0o777, False, -errno.ENOTDIR)
    assert mode(target) == 0o600
    change(leaf, 0, False)
    change(leaf, 0o004, False)
    assert mode(leaf) == 4
    change(tree, 0o700, False)
    assert mode(tree) == 0o700 and mode(leaf) == 4
    change(tree, 0o755, cancel=callback(lambda _: 1), expected=-errno.ECANCELED)
    assert mode(tree) == 0o700
    deep = base / "deep"
    deep.mkdir()
    path = deep
    for _ in range(64):
        path /= "d"
        path.mkdir()
    assert change(deep, 0o755).verified == 65
    (path / "too-deep").mkdir()
    change(deep, 0o755, expected=-errno.ELOOP)
    fifo = base / "pipe"
    os.mkfifo(fifo)
    change(fifo, 0o777, expected=-errno.ENOTSUP)
    print("PASS selected and intermediate links refused, single mode, cancel, depth 64/65 and FIFO")
