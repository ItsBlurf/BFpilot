"""Offline Files shortcuts, drive removal and deliberate session-only NTFS writes.

Playwright intercepts all URLs. Pass an optional directory for screenshots.
"""
import sys
from pathlib import Path
from urllib.parse import urlsplit, parse_qs
from ui_harness import VIEWPORTS, session, overflow, run_axe

assets = Path(__file__).resolve().parents[2] / "assets"
out = Path(sys.argv[1]) if len(sys.argv) > 1 else None
if out:
    out.mkdir(parents=True, exist_ok=True)
ROOT = "/@ntfs-image"
READ, WRITE = "a" * 32, "b" * 32
READ_PATH, WRITE_PATH = ROOT + "/" + READ, ROOT + "/" + WRITE
OPEN = dict(path=["/dev/da1"], partition=["1"], writable=["0"])
ENABLE = dict(enableWrites=[READ_PATH])
DENIED = "Close WFM and finish any active transfers before enabling NTFS writes."
STALE = "Open this NTFS drive again before enabling writes."

for view in VIEWPORTS:
    pw, browser, page, errors = session(view, False)
    hint, mode = "one", "read"
    scans, selected, listed, prompts = [], [], [], []
    accept = False
    disk = dict(path="/dev/da1", partition=1, size=1000000000, generation=READ)
    current = None

    def answer(dialog):
        prompts.append(dialog.message)
        if accept:
            dialog.accept()
        else:
            dialog.dismiss()

    def respond(route):
        global current
        u = urlsplit(route.request.url)
        if u.path in ("/", "/languages.js", "/sections.js", "/icon.png"):
            return route.fulfill(path=assets / (u.path[1:] or "files.html"))
        if u.path == "/features.js":
            return route.fulfill(content_type="application/javascript", body="window.BFOff=[]")
        data = dict(ok=True)
        if u.path == "/api/fs/places":
            data.update(usbDevices=hint, places=[dict(kind="internal", label="Data", path="/data")])
        if u.path == "/api/fs/list":
            path = parse_qs(u.query)["path"][0]
            data.update(path=path, entries=[])
            if path.startswith(ROOT):
                listed.append(path)
                data.update(readOnly=True, protocol="ntfs")
                if path == ROOT:
                    data.update(entries=[dict(name=current, dir=True)])
                else:
                    assert path == ROOT + "/" + current
                    data.update(canMkdir=current == WRITE)
        if u.path == "/api/storage/titles":
            data.update(titles=[])
        if u.path == "/api/storage/largest":
            data.update(results=[])
        if u.path == "/api/fs/ntfs/drives":
            assert route.request.headers["x-bfpilot-action"] == "page"
            scans.append(hint)
            data.update(drives=[disk])
        if u.path == "/api/fs/ntfs/volume":
            assert route.request.headers["x-bfpilot-action"] == "page"
            assert route.request.method == "POST"
            args = parse_qs(u.query)
            selected.append(args)
            if args == OPEN:
                current = "c" * 32 if mode == "swapped" else READ
            elif args == ENABLE:
                assert prompts and accept and current == READ and listed[-1] == ROOT
                if mode == "busy":
                    return route.fulfill(status=409, json=dict(ok=False, error=DENIED))
                assert mode == "write"
                current = WRITE
            else:
                assert args == dict(clear=["1"])
                current = None
            data.update(root=ROOT, path=disk["path"], selected=bool(current), writable=current == WRITE)
            if args == OPEN:
                data["openedGeneration"] = current
        return route.fulfill(json=data)

    def at(path):
        page.wait_for_function("p => !state.loadingPath && state.path === p", arg=path)

    def storage():
        page.click('#sections [data-section="storage"]')
        page.wait_for_selector('.sx-ntfs-write')
        return page.locator('.sx-ntfs-write')

    try:
        page.set_default_timeout(6000)
        page.route("**/*", respond)
        page.on("dialog", answer)
        page.goto("http://bfpilot.test/")
        drive = page.locator("#places [data-ntfs]")
        if page.get_attribute("#rail-toggle", "aria-expanded") == "false":
            page.click("#rail-toggle")
        drive.wait_for()
        assert "Read only" in drive.inner_text()
        assert not selected and not overflow(page)
        page.evaluate("refreshPlaces(true)")
        assert scans == ["one"]
        drive.click()
        at(READ_PATH)
        assert selected == [OPEN] and not prompts and page.is_disabled("#new-folder")
        hint = "0"
        page.evaluate("refreshPlaces(true)")
        assert not drive.count()
        hint = "two"
        page.evaluate("refreshPlaces(true)")
        drive.wait_for()
        assert scans == ["one", "two"] and len(selected) == 1 and not errors, errors

        # Refusing the confirmation must leave the previous selection alone.
        enable = storage()
        enable.scroll_into_view_if_needed()
        assert not overflow(page)
        if out:
            page.screenshot(path=out / (view[0] + "-ntfs-storage.png"))
        enable.click()
        assert len(prompts) == 1 and selected == [OPEN]
        assert all(s in prompts[0] for s in ("NTFS drive 1", "da1", "session", "Back up", "WFM", "eject"))
        assert not run_axe(page), run_axe(page)

        # A different drive in the same slot is never upgraded.
        mode, accept = "swapped", True
        enable.click()
        page.wait_for_function("s => document.getElementById('toast').textContent === s", arg=STALE)
        assert selected == [OPEN, OPEN] and len(prompts) == 2
        mode = "busy"
        storage().click()
        page.wait_for_function("s => document.getElementById('toast').textContent === s", arg=DENIED)
        assert selected[-2:] == [OPEN, ENABLE] and current == READ and len(prompts) == 3

        mode = "write"
        listed.clear()
        storage().click()
        at(WRITE_PATH)
        assert selected[-2:] == [OPEN, ENABLE] and len(prompts) == 4
        assert listed == [ROOT, ROOT, WRITE_PATH] and not page.is_disabled("#new-folder")
        if not page.is_visible("#close-ntfs"):
            page.click("#more-menu summary")
        page.click("#close-ntfs")
        at("/data")
        assert selected[-1] == dict(clear=["1"]) and current is None
        drive.click()
        at(READ_PATH)
        assert selected[-1] == OPEN and page.is_disabled("#new-folder")
        assert len(prompts) == 4 and not errors, errors
        # Missing discovery identity never permits a write request.
        disk.pop("generation")
        before = len(selected)
        storage().click()
        page.wait_for_function("s => document.getElementById('toast').textContent === s", arg=STALE)
        assert len(selected) == before

        # A keyboard/controller user can identify and decline the translated prompt.
        disk["generation"] = READ
        accept = False
        page.evaluate("BFText.set('xlarge')")
        for lang in ("de", "fr", "it", "ar"):
            page.evaluate("lang => BF.setLanguage(lang, true)", lang)
            button = storage()
            assert button.inner_text() != "Enable writing"
            button.scroll_into_view_if_needed()
            assert not overflow(page), (lang, overflow(page))
            assert button.evaluate("b => b.scrollWidth <= b.clientWidth+1 && b.scrollHeight <= b.clientHeight+2")
            button.focus()
            page.keyboard.press("Enter")
            assert "WFM" in prompts[-1] and "da1" in prompts[-1] and "Enable writing" not in prompts[-1]
            assert len(selected) == before
            page.click('[data-section=files]')
        assert len(prompts) == 9 and not errors, errors
        print("PASS", view[0])
    finally:
        browser.close()
        pw.stop()
