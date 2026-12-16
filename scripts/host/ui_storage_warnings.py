"""Exercise incomplete Storage results in Chromium. No server or console needed."""
import sys
from pathlib import Path
from urllib.parse import urlparse

from ui_harness import VIEWPORTS, overflow, run_axe, session

ASSETS = Path(__file__).resolve().parents[2] / "assets"
OUT = Path(sys.argv[1]) if len(sys.argv) > 1 else None
if OUT:
    OUT.mkdir(exist_ok=True, parents=True)


def fixture(route):
    url = urlparse(route.request.url)
    if url.path == "/":
        return route.fulfill(path=ASSETS / "files.html", content_type="text/html; charset=utf-8")
    if url.path == "/icon.png":
        return route.fulfill(path=ASSETS / "icon.png", content_type="image/png")
    if url.path == "/features.js":
        return route.fulfill(body="window.BFOff = [];", content_type="text/javascript")
    if url.path == "/sections.js":
        return route.fulfill(path=ASSETS / "sections.js", content_type="text/javascript; charset=utf-8")
    data = dict(ok=True)
    if url.path == "/api/storage/titles":
        data.update(titles=[], truncated=True)
    elif url.path == "/api/storage/largest":
        folders = "kind=folders" in url.query
        data.update(results=[dict(path="/data/Movies/video.mp4", size=7000000)],
                    builtAt=1780000000, indexedRoot="/data", indexTruncated=not folders,
                    partial=folders, stale=True)
    elif url.path == "/api/fs/places":
        data.update(places=[dict(kind="internal", path="/data", totalBytes=1000000000,
                                 freeBytes=512000000, statvfs=True)])
    elif url.path == "/api/fs/list":
        data.update(path="/", entries=[])
    route.fulfill(json=data)


for vp in VIEWPORTS:
    pw, browser, page, errors = session(vp)
    try:
        page.set_default_timeout(5000)
        page.route("**/*", fixture)
        page.goto("http://bfpilot.test/")
        page.click('#sections [data-section="storage"]')
        for view in ("overview", "files", "folders", "titles"):
            if view != "overview":
                page.click(f'.sx-nav [data-view="{view}"]')
            if view != "titles":
                for message in ("Some files are missing", "Only /data was indexed", "Files changed since"):
                    page.locator(".sx-warn", has_text=message).first.wait_for()
            if view in ("overview", "titles"):
                page.locator(".sx-warn", has_text="Only part of the list").first.wait_for()
            checks = (run_axe(page), overflow(page), errors)
            assert not any(checks), (vp[0], view, checks)
            if OUT and view == "overview":
                page.screenshot(path=OUT / (vp[0] + "-warnings.png"))
        print("PASS Storage warnings", vp[0])
    finally:
        browser.close()
        pw.stop()
