"""Files UI checks on a disposable local host. Uses real disk and server responses."""

import time
from urllib.parse import urlsplit, quote
from urllib.request import urlopen
from ui_harness import session, VIEWPORTS, URL
from ui_permissions import scratch_path, api, absent, cleanup

if urlsplit(URL).hostname != "127.0.0.1" or not api("status")["version"].endswith(
    "-host"
):
    raise SystemExit("Requires a disposable loopback host")
T = scratch_path()
assert T.startswith("/data/bfpilot-chmod-") and absent(T)
pw, b, p, errs = session(VIEWPORTS[3], False)
p.set_default_timeout(6000)


def data(path):
    return urlopen(URL + "fs" + quote(path), timeout=20).read()


def names(path):
    return {x["name"] for x in api("fs/list", path=path)["entries"]}


def upload(name, body, path=T):
    return api("fs/upload", body, path=path, filename=name, overwrite=1)


def mode(name):
    return api("fs/stat", path=T + "/" + name)["mode"]


def wait():
    for _ in range(200):
        if not api("fs/job/status")["busy"]:
            return
        time.sleep(0.05)
    raise TimeoutError(T)


def click(id):
    if (
        not p.is_visible("#" + id)
        and p.is_visible("#more-menu summary")
        and p.locator("#more-panel #" + id).count()
    ):
        p.click("#more-menu summary")
    p.click("#" + id)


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
    p.goto(URL + "#" + quote(path, safe=""))
    p.reload()
    p.wait_for_function("path=>state.path===path && !state.loadingPath", arg=path)


api("fs/mkdir", path=T)
try:
    upload("note.txt", b"old")
    view(T)
    sel("note.txt")
    api("fs/rename", src=T + "/note.txt", dst=T + "/safe.txt")
    api("fs/mkdir", path=T + "/note.txt")
    upload("keep.txt", b"new", T + "/note.txt")
    reply("")
    click("delete")
    ready()
    assert data(T + "/safe.txt") == b"old" and data(T + "/note.txt/keep.txt") == b"new"
    print("PASS stale delete", flush=True)
    upload("queued.txt", b"approved")
    view(T)

    def replace_during_approval(dialog):
        upload("queued.txt", b"second writer")
        dialog.accept()

    p.once("dialog", replace_during_approval)
    p.evaluate("""() => uploadFiles([new File(['first'], 'fresh.txt'),
        new File(['do not overwrite'], 'queued.txt')],false)""")
    ready()
    assert (
        data(T + "/queued.txt") == b"second writer"
        and data(T + "/fresh.txt") == b"first"
    )
    print("PASS queued replacement", flush=True)
    api("fs/mkdir", path=T + "/sticky")
    upload("owner&.txt", b"private")
    for name, bits in [("sticky", "1777"), ("owner&.txt", "0600")]:
        api("fs/chmod", dict(path=T + "/" + name, mode=bits, recursive=0))
        wait()
        assert mode(name) == int(bits, 8)

    def probe(name, expected):
        sel(name)
        click("chmod")
        p.wait_for_selector("#chmod-octal")
        assert int(p.input_value("#chmod-octal"), 8) == mode(name)
        p.click("#chmod-ow")
        assert int(p.input_value("#chmod-octal"), 8) == expected
        click("chmod-modal-apply")
        p.wait_for_selector("#chmod-overlay", state="hidden")
        ready()
        assert mode(name) == expected

    view(T)
    probe("sticky", 0o1775)
    view(T)
    api("fs/search/rebuild", root=T)
    for _ in range(100):
        if not api("fs/search/status")["running"]:
            break
        time.sleep(0.05)
    p.fill("#search-query", "owner&")
    click("search-go")
    p.wait_for_selector(".search-result")
    assert "owner&.txt" in p.locator(".search-result").first.inner_text()
    probe("owner&.txt", 0o602)
    print("PASS Search permissions, ampersand and sticky bit", flush=True)
    note = "long-" + "z" * 160 + ".txt"
    raw = b"first\r\nsecond\rthird\n"
    upload(note, raw)
    view(T)
    sel(note)
    click("edit-file")
    p.wait_for_selector("#editor-textarea:enabled")
    for w, h in [(390, 844), (844, 390), (1280, 720), (1540, 700)]:
        p.set_viewport_size(dict(width=w, height=h))
        assert p.evaluate("""()=>['editor-title','editor-save','editor-close','editor-textarea'].every(id=>{
    const r=document.getElementById(id).getBoundingClientRect()
    return r.left>=0 && r.right<=innerWidth && r.bottom<=innerHeight})""")
    click("editor-save")
    p.wait_for_selector("#editor-overlay", state="hidden")
    assert data(T + "/" + note) == raw
    view(T)
    sel(note)
    click("edit-file")
    p.fill("#editor-textarea", "unsaved draft")
    for key in ["Tab", "Shift+Tab"]:
        for _ in range(10):
            p.keyboard.press(key)
            assert p.evaluate("!!document.activeElement.closest('#editor-overlay')")
    assert p.input_value("#editor-textarea") == "unsaved draft"
    reply("")
    click("editor-close")
    upload("bad.jpg", b"not an image")
    view(T)
    sel("bad.jpg")
    click("edit-file")
    p.wait_for_selector("#image-error:visible")
    p.keyboard.press("Escape")
    assert not p.is_visible("#image-overlay")
    print(
        "PASS draft focus, mixed line endings, damaged images and screen sizes",
        flush=True,
    )
    assert api("fs/mkdir", path=T + "/dst")["ok"]
    for verb in ("copy", "move"):
        for grouped in (False, True):
            name = f"prompt-{verb}-{grouped}.txt"
            extra = "extra-" + name
            upload(name, b"src")
            upload(name, b"first", T + "/dst")
            if grouped:
                upload(extra, b"keep")
            view(T)
            sel(name)
            if grouped:
                sel(extra)
            click(verb)
            go(T + "/dst")

            def swap(dialog):
                api("fs/rename", src=T + "/dst/" + name, dst=T + "/dst/old-" + name)
                upload(name, b"new user data", T + "/dst")
                dialog.accept()

            p.once("dialog", swap)
            click("paste")
            ready()
            assert data(T + "/dst/" + name) == b"new user data"
            assert data(T + "/" + name) == b"src"
            if grouped:
                assert extra not in names(T + "/dst") and data(T + "/" + extra) == b"keep"
    print("PASS replacement while single and batch copy/move dialogs are open")
    for parent in ("A", "B"):
        api("fs/mkdir", path=T + "/" + parent)
        upload("matching-notes.txt", parent.encode(), T + "/" + parent)
    view(T)
    api("fs/search/rebuild", root=T)
    for _ in range(100):
        if not api("fs/search/status")["running"]:
            break
        time.sleep(0.05)
    p.fill("#search-query", "matching-notes")
    click("search-go")
    p.wait_for_selector(".search-result")
    rows = p.locator(".search-result")
    assert rows.count() == 2
    for i in range(2):
        rows.nth(i).locator("input[type=checkbox]").check()
    click("move")
    go(T + "/dst")
    click("paste")
    ready()
    assert "same name" in p.inner_text("#toast")
    assert "matching-notes.txt" not in names(T + "/dst")
    for parent in ("A", "B"):
        assert data(T + "/" + parent + "/matching-notes.txt") == parent.encode()
    print("PASS duplicate names from Search keep both originals")
    for path in [T, T + "/dst"]:
        sub = path + "/logs"
        assert api("fs/mkdir", path=sub)["ok"]
        assert api("fs/mkdir", path=sub + "/archive")["ok"]
        assert upload("common.txt", ("owner " + path).encode(), sub + "/archive")["ok"]
    assert upload("new.txt", b"added", T + "/logs")["ok"]
    assert upload("old.txt", b"existing", T + "/dst/logs")["ok"]
    view(T)
    sel("logs")
    click("copy")
    go(T + "/dst")
    dialogs = []

    def dlg(d):
        dialogs.append(d.message)
        print("prompt", d.message)
        d.accept()

    p.on("dialog", dlg)
    click("paste")
    p.wait_for_timeout(900)
    ready()
    assert names(T + "/dst/logs") == {"old.txt", "new.txt", "archive"}
    assert "replace matching files" in dialogs[-1]
    assert data(T + "/dst/logs/archive/common.txt") == ("owner " + T).encode()
    p.remove_listener("dialog", dlg)
    for f in ["a", "b", "c"]:
        assert upload(f, b"src" + f.encode())["ok"]
    assert upload("b", b"dstb", T + "/dst")["ok"]
    view(T)
    for f in ["a", "b", "c"]:
        sel(f)
    click("move")
    go(T + "/dst")
    reply(None)
    click("paste")
    p.wait_for_timeout(900)
    ready()
    assert data(T + "/dst/b") == b"dstb" and data(T + "/b") == b"srcb"
    for moved in ("a", "c"):
        assert (
            moved not in names(T)
            and data(T + "/dst/" + moved) == b"src" + moved.encode()
        )
    assert p.evaluate("state.clipboard.entries.map(e=>e.name)") == ["b"]
    p.on("dialog", dlg)
    click("paste")
    p.wait_for_timeout(900)
    ready()
    assert data(T + "/dst/b") == b"srcb" and "b" not in names(T)
    for f in ["one", "two", "three"]:
        assert upload(f, b"DATA" + f.encode())["ok"]
    assert upload("four", b"other", T + "/dst")["ok"]
    view(T)
    sel("one")
    click("move")
    go(T + "/dst")
    held = []
    p.route("**/api/fs/move", lambda r: held.append((r, r.fetch())))
    click("paste")
    p.wait_for_timeout(300)
    assert len(held) == 1
    wait()
    sel("four")
    click("copy")
    print("new clipboard", p.inner_text("#clipboard-status"))
    rt, res = held.pop()
    rt.fulfill(response=res)
    p.wait_for_timeout(900)
    print(
        "after earlier reply", p.inner_text("#clipboard-status"), p.inner_text("#toast")
    )
    assert p.evaluate("state.clipboard.entries.map(e=>e.name)") == ["four"]
    view(T)
    sel("two")
    click("move")
    go(T + "/dst")
    click("paste")
    p.wait_for_timeout(300)
    assert len(held) == 1
    wait()
    api("fs/copy", dict(src=T + "/three", dst=T + "/dst", overwrite="0"))
    wait()
    rt, res = held.pop()
    rt.fulfill(response=res)
    p.wait_for_timeout(900)
    print("second result", p.inner_text("#clipboard-status"), p.inner_text("#toast"))

    assert "Moved" not in p.inner_text("#toast")
    assert p.evaluate("state.clipboard.entries.map(e=>e.name)") == ["two"]
    assert data(T + "/dst/three") == b"DATAthree" and not errs, errs
    print("PASS merge, retry, replacement clipboard and job mismatch")
finally:
    b.close()
    pw.stop()
    wait()
    cleanup(T)
