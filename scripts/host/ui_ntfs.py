"""Automatic USB hints, explicit volume selection and hot removal in Files."""
from pathlib import Path
from urllib.parse import urlsplit, parse_qs
from ui_harness import VIEWPORTS, session, overflow

assets = Path(__file__).resolve().parents[2] / "assets"
for view in VIEWPORTS:
    pw, browser, page, errors = session(view, False)
    hint = "one"
    scans, selected = [], []

    def respond(route):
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
            entries = [dict(name="a"*32, dir=True)] if path == "/@ntfs-image" else []
            data.update(path=path, entries=entries)
        if u.path == "/api/fs/ntfs/drives":
            assert route.request.headers["x-bfpilot-action"] == "page"
            scans.append(hint)
            data.update(drives=[dict(path="/dev/da1", partition=1, size=1000000000)])
        if u.path == "/api/fs/ntfs/volume":
            assert route.request.method == "POST"
            selected.append(parse_qs(u.query))
            data.update(root="/@ntfs-image")
        return route.fulfill(json=data)

    try:
        page.set_default_timeout(6000)
        page.route("**/*", respond)
        page.goto("http://bfpilot.test/")
        drive = page.locator("#places [data-ntfs]")
        drive.wait_for()
        assert "Read only" in drive.inner_text()
        assert not selected and not overflow(page)
        page.evaluate("refreshPlaces(true)")
        assert scans == ["one"]
        drive.click()
        page.wait_for_function("document.querySelector('#path').value.includes('/@ntfs-image/')")
        assert selected == [dict(path=["/dev/da1"], partition=["1"], writable=["0"])]
        hint = "0"
        page.evaluate("refreshPlaces(true)")
        assert not drive.count()
        hint = "two"
        page.evaluate("refreshPlaces(true)")
        drive.wait_for()
        assert scans == ["one", "two"] and len(selected) == 1 and not errors, errors
        print("PASS", view[0])
    finally:
        browser.close()
        pw.stop()
