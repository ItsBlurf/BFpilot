"""Verify real picker inputs, downloads and disk results on a disposable PC server."""

import secrets
import tarfile
import tempfile
import urllib.request as u
import urllib.parse as q
from pathlib import Path as P

from ui_harness import session, VIEWPORTS, URL
from ui_permissions import api, absent, cleanup

base = URL.rstrip("/")
if (
    not __debug__
    or q.urlsplit(base).hostname != "127.0.0.1"
    or not api("status")["version"].endswith("-host")
):
    raise SystemExit("Requires a disposable loopback host fixture")
T = "/data/workflow-" + secrets.token_hex(8)
assert absent(T)


def names(t):
    return {x["name"] for x in api("fs/list", path=t)["entries"]}


def data(t):
    with u.urlopen(base + "/fs" + q.quote(t), timeout=12) as response:
        return response.read(4096)


pw, b, p, errs = session(VIEWPORTS[3], False)
p.set_default_timeout(8500)


def click(control):
    if (
        not p.is_visible("#" + control)
        and p.is_visible("#more-menu summary")
        and p.locator("#more-panel #" + control).count()
    ):
        p.click("#more-menu summary")
    p.click("#" + control)


def sel(name):
    p.get_by_role("checkbox", name="Select " + name, exact=True).check()


def reply(value):
    def on(x):
        print("prompt", x.message[:80])
        if value is None:
            x.dismiss()
        else:
            x.accept(value)

    p.once("dialog", on)


def go(path):
    p.fill("#path", path)
    click("go")
    p.wait_for_function("path=>state.path===path && !state.loadingPath", arg=path)


def ready():
    p.wait_for_function(
        "!state.jobTimer && !state.uploadBusy && !state.loadingPath && !state.pageQueue && !state.downloadQueue"
    )
    p.wait_for_timeout(300)


def view(path):
    p.goto(base + "/#" + q.quote(path, safe=""))
    p.reload()
    p.wait_for_function("path=>state.path===path && !state.loadingPath", arg=path)


created = False
try:
    api("fs/mkdir", path=T)
    created = True
    with tempfile.TemporaryDirectory() as tmp:
        local = P(tmp) / "Vacation"
        (local / "sub").mkdir(parents=True)
        (local / "A.txt").write_bytes(b"first")
        (local / "sub" / "file #1.txt").write_bytes(b"Unicode")
        (local / "sub" / "empty.txt").write_bytes(b"")
        view(T)
        click("rail-toggle")
        click("rail-toggle")
        reply("Dest")
        click("new-folder")
        p.wait_for_selector('.file-row:has-text("Dest")')
        reply("from-ui.txt")
        click("new-text")
        p.fill("#editor-textarea", "Hello 你好")
        click("editor-save")
        p.wait_for_selector("#editor-overlay", state="hidden")
        assert data(T + "/from-ui.txt").decode() == "Hello 你好"
        print("PASS folder, new text, edit, save, UTF8")
        view(T)
        with p.expect_file_chooser() as h:
            click("upload-folder")
        h.value.set_files(str(local.resolve()))
        p.wait_for_selector('.file-row:has-text("Vacation")')
        ready()
        assert (
            data(T + "/Vacation/sub/file #1.txt") == b"Unicode"
            and data(T + "/Vacation/sub/empty.txt") == b""
        )
        print("PASS folder picker, relative names, empty file")
        with p.expect_file_chooser() as h:
            click("upload-files")
        h.value.set_files([str(local / "A.txt"), str(local / "sub" / "file #1.txt")])
        p.wait_for_selector('.file-row:has-text("A.txt")')
        ready()
        print("PASS multi upload")
        for mode in ["combined", "individual"]:
            received = []
            p.on("download", lambda x, dest=received: dest.append(x))
            view(T)
            sel("A.txt")
            sel("file #1.txt")
            if not p.is_visible("#download-mode"):
                p.click("#more-menu summary")
            p.select_option("#download-mode", mode)
            click("download")
            ready()
            for _ in range(40):
                if len(received) == (2 if mode == "individual" else 1):
                    break
                p.wait_for_timeout(100)
            assert len(received) == (2 if mode == "individual" else 1), mode
            if mode == "combined":
                with tarfile.open(received[0].path()) as tf:
                    assert {tf.extractfile(x).read() for x in tf if x.isfile()} == {
                        b"first",
                        b"Unicode",
                    }
            else:
                assert {a.path().read_bytes() for a in received} == {
                    b"first",
                    b"Unicode",
                }
            print("PASS", mode, "download bytes")
        view(T)
        sel("A.txt")
        click("copy")
        click("clear-clipboard")
        assert not p.is_enabled("#paste")
        if p.is_visible("#clear-selection"):
            click("clear-selection")
        sel("A.txt")
        sel("file #1.txt")
        click("move")
        go(T + "/Dest")
        click("paste")
        ready()
        assert names(T + "/Dest") == {"A.txt", "file #1.txt"} and "A.txt" not in names(
            T
        )
        print("PASS clipboard clear, move and paste")
        view(T + "/Dest")
        sel("A.txt")
        sel("file #1.txt")
        reply(None)
        click("delete")
        assert len(names(T + "/Dest")) == 2
        reply("")
        click("delete")
        ready()
        assert not names(T + "/Dest")
        print("PASS delete cancel, confirm, disk verification", errs)
        assert not errs
finally:
    b.close()
    pw.stop()
    if created:
        cleanup(T)
