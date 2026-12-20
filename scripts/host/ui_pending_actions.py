"""Local browser regressions for pending edits, path drafts and copy preferences."""
from pathlib import Path
from time import monotonic
from urllib.parse import urlsplit

from ui_harness import VIEWPORTS, session

ASSETS = Path(__file__).resolve().parents[2] / "assets"


def check(view):
    pw, browser, page, errors = session(view, False)
    page.set_default_timeout(6000)
    pending = []
    searches = []
    logs = []
    clears = []
    prefs = dict(text_size="normal", copy_mode="paste")
    file = dict(text="original", version="first", writable=True)

    def answer(route):
        path = urlsplit(route.request.url).path
        if path in ("/", "/sections.js", "/languages.js", "/icon.png"):
            return route.fulfill(path=ASSETS / (path[1:] or "files.html"))
        if path == "/features.js":
            return route.fulfill(content_type="application/javascript", body="")
        if path == "/api/diag/logs":
            if "clear=1" in route.request.url:
                clears.append(route)
            else:
                logs.append(route)
            return
        if path == "/fs/data/BFpilot/boot.log":
            return route.fulfill(body="boot record")
        if path == "/api/fs/search":
            searches.append(route)
            return
        if path in ("/api/fs/text/save", "/api/settings/prefs") and route.request.method == "POST":
            pending.append(route)
            return
        data = {}
        if path == "/api/fs/list":
            data["entries"] = [dict(name="letters.txt", dir=False, size=8, mode=420)]
        elif path == "/api/fs/text":
            data = file
        elif path == "/api/settings/prefs":
            data = prefs
        elif path == "/api/settings/system":
            data.update(fan=dict(on=False, supported=False), temps={})
        route.fulfill(json=data)

    def start_save(button, endpoint):
        with page.expect_request(lambda r: urlsplit(r.url).path == endpoint and r.method == "POST"):
            page.click(button)
        return delayed(pending)

    def delayed(queue):
        # Playwright may fire the request event just before its route callback.
        deadline = monotonic() + 5
        while not queue and monotonic() < deadline:
            page.wait_for_timeout(20)
        assert len(queue) == 1, queue
        return queue.pop()

    try:
        page.route("**/*", answer)
        page.goto("http://127.0.0.1:18788/#/data")
        row = page.locator(".file-row").filter(has_text="letters.txt")
        row.wait_for()

        draft = "/data/New folder"
        page.fill("#path", draft)
        page.set_viewport_size(dict(width=view[1], height=view[2] - 120))
        page.evaluate("() => new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r)))")
        assert page.input_value("#path") == draft
        page.fill("#path", "/data")

        page.fill("#search-query", "old")
        page.click("#search-go")
        stale = delayed(searches)
        page.click("#search-clear")
        row.wait_for()
        stale.fulfill(json=dict(results=[dict(path="/data/old.txt", name="old.txt")]))
        page.wait_for_timeout(150)
        assert row.is_visible() and not page.evaluate("state.search.active")

        page.fill("#search-query", "old")
        page.click("#search-go")
        stale = delayed(searches)
        page.fill("#search-query", "new")
        page.click("#search-go")
        delayed(searches).fulfill(json=dict(results=[dict(path="/data/new.txt", name="new.txt")]))
        page.wait_for_selector(".file-row:has-text('new.txt')")
        stale.fulfill(status=500, json=dict(ok=False, error="old search failed"))
        page.wait_for_timeout(150)
        assert page.is_visible(".file-row:has-text('new.txt')")
        page.click("#search-clear")
        row.wait_for()

        row.locator(".name").dblclick()
        page.fill("#editor-textarea", "saved value")
        req = start_save("#editor-save", "/api/fs/text/save")
        assert not page.is_editable("#editor-textarea")
        assert req.request.post_data == "saved value"
        req.fulfill(status=409, json=dict(ok=False, error="changed"))
        page.wait_for_selector("#editor-textarea:read-write")
        assert page.input_value("#editor-textarea") == "saved value"
        page.fill("#editor-textarea", "changed again")
        req = start_save("#editor-save", "/api/fs/text/save")
        file.update(text=req.request.post_data, version="second")
        req.fulfill(json=dict(ok=True, version=file["version"]))
        page.wait_for_selector("#editor-textarea", state="hidden")
        page.wait_for_function("!state.loadingPath")
        row.locator(".name").dblclick()
        page.wait_for_selector("#editor-textarea:read-write")
        assert page.input_value("#editor-textarea") == "changed again"
        page.click("#editor-close")

        row.locator("input").check()
        page.click("#copy")
        page.click("[data-section=settings]")
        dest = ".sx-chips [data-key=folder]"
        both = ".sx-chips [data-key=both]"
        req = start_save(dest, "/api/settings/prefs")
        assert page.is_disabled(both)
        page.locator(dest).evaluate("b => b.click()")
        assert not pending
        req.fulfill(status=500, json=dict(ok=False, error="save refused"))
        page.wait_for_selector(both + ":enabled")
        assert page.evaluate("window.BFCopy === 'paste' && !!state.clipboard")

        req = start_save(both, "/api/settings/prefs")
        assert page.is_disabled(dest)
        prefs["copy_mode"] = "both"
        req.fulfill(json=dict(ok=True))
        page.wait_for_selector(both + '[aria-pressed="true"]')
        assert page.evaluate("window.BFCopy === 'both' && !!state.clipboard")
        with page.expect_request("**/api/diag/logs?fmt=text*"):
            page.click("#view-logs")
        page.select_option("#log-select", "boot")
        page.wait_for_function("document.querySelector('#log-content').textContent === 'boot record'")
        assert page.is_disabled("#log-clear")
        delayed(logs).fulfill(body="late live log")
        page.wait_for_timeout(150)
        assert page.inner_text("#log-content") == "boot record"

        with page.expect_request("**/api/diag/logs?fmt=text*"):
            page.select_option("#log-select", "live")
        delayed(logs).fulfill(body="live record")
        with page.expect_request("**/api/diag/logs?clear=1"):
            page.click("#log-clear")
        delayed(clears).fulfill(status=500, json=dict(ok=False, error="refused"))
        page.wait_for_selector("#toast.err")
        assert "refused" in page.inner_text("#toast")
        with page.expect_request("**/api/diag/logs?clear=1"):
            page.click("#log-clear")
        with page.expect_request("**/api/diag/logs?fmt=text*"):
            delayed(clears).fulfill(json=dict(ok=True, cleared=True))
        page.wait_for_selector("#toast.ok")
        page.keyboard.press("Escape")
        page.wait_for_selector("#log-overlay", state="hidden")
        delayed(logs).fulfill(body="received after close")
        page.wait_for_timeout(2300)  # the normal polling period is two seconds
        assert not logs and not clears
        assert not errors and not pending, (errors, pending)
        print("PASS", view[0], "path draft, delayed searches, pending editor and copy saves, stale logs, clear and Escape")
    finally:
        browser.close()
        pw.stop()


if __name__ == "__main__":
    for viewport in (VIEWPORTS[0], VIEWPORTS[-1]):
        check(viewport)
