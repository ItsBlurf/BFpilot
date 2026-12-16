"""Copy and move in Files: Copy & paste, Send to folder or both, chosen in Settings.

Usage: python scripts/host/ui_copy_mode.py [SCREENSHOT_FOLDER]   (against ui-env)
"""
import json
import sys
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ui_harness import URL, VIEWPORTS, session  # noqa: E402

failures = 0
shots = Path(sys.argv[1]) if len(sys.argv) > 1 else None
T = "/data/ui-copy-mode"


def check(ok, label, detail=""):
    global failures
    if not ok:
        failures += 1
        print("FAIL", label, detail, flush=True)


def call(route, data=None, **args):
    url = URL + route + ("?" + urllib.parse.urlencode(args) if args else "")
    req = urllib.request.Request(url, data=data, headers={"X-BFpilot-Action": "extras"})
    return json.loads(urllib.request.urlopen(req).read())


def choose(mode):
    call("api/settings/prefs", b"", copy_mode=mode)


def names(path):
    return sorted(e["name"] for e in call("api/fs/list", path=path)["entries"])


def shown(page):
    return page.evaluate("""() => ['#send-to-folder', '#copy-paste'].map(s => !!document.querySelector(s).offsetParent)
        .concat(['target-path', 'copy-target', 'move-target', 'copy', 'move', 'paste'].map(i => !!document.getElementById(i).offsetParent))""")


def pick(page, name):
    page.locator(f'.file-row:has-text("{name}") input[type=checkbox]').first.check()


def idle(page, want, path):
    for _ in range(60):
        if names(path) == want and not call("api/fs/job/status")["busy"]:
            return True
        page.wait_for_timeout(100)
    return False


WANT = {"both": [True] * 8, "paste": [False, True, False, False, False, True, True, True], "folder": [True, False, True, True, True, False, False, False]}
call("api/settings/prefs", b"", text_size="normal")
for view in VIEWPORTS:
    pw, browser, page, errors = session(view, False)
    for mode in ("both", "paste", "folder"):
        choose(mode)
        page.goto(URL)
        page.wait_for_selector(".file-row")
        page.wait_for_timeout(300)
        check(shown(page) == WANT[mode], f"{view[0]} {mode}: the right buttons", shown(page))
        fits = page.evaluate("() => { const a = document.querySelector('.target'); return [a.scrollHeight - a.clientHeight, document.scrollingElement.scrollWidth - innerWidth]; }")
        check(fits[1] <= 0, f"{view[0]} {mode}: no sideways scrolling", fits)
        if view[0] == "ps5-tv" and mode != "both":
            check(fits[0] <= 0, f"{mode}: the box needs no scrolling on the TV", fits)
        if shots:
            page.locator(".target").scroll_into_view_if_needed()
            page.screenshot(path=str(shots / f"copy-{view[0]}-{mode}.png"))
    page.click('#sections [data-section="settings"]')
    page.wait_for_selector("#sx-on-fan")
    page.wait_for_timeout(300)
    lines = page.evaluate("() => [...document.querySelectorAll('.sx-set .sx-chips button')].map(b => { const r = document.createRange(); r.selectNodeContents(b); return r.getClientRects().length; })")
    check(lines == [1] * 10, view[0] + " choices stay on one line", lines)
    check(not errors, view[0] + " no page errors", errors)
    browser.close()
    pw.stop()

# Chosen in Settings: at once, saved, and the choice does the work.
choose("both")
call("api/fs/mkdir", path=T)
for d in ("a", "b"):
    call("api/fs/mkdir", path=f"{T}/{d}")
for n in ("one", "two", "three"):
    call("api/fs/mkdir", path=f"{T}/a/{n}")
pw, browser, page, errors = session(VIEWPORTS[0], False)
page.on("dialog", lambda d: d.accept())
try:
    page.goto(URL)
    page.wait_for_selector(".file-row")

    def settings(label):
        page.click('#sections [data-section="settings"]')
        page.wait_for_selector("#sx-on-fan")
        page.wait_for_timeout(300)
        page.click(f'.sx-chips button:text-is("{label}")')
        page.wait_for_timeout(300)
        picked = page.evaluate("() => [...document.querySelectorAll('[aria-label=\"Copy and move\"] [aria-pressed=\"true\"]')].map(b => b.innerText)")
        check(picked == [label] and page.evaluate("() => document.activeElement.innerText") == label, label + " is picked and stays in focus", picked)
        page.click('#sections [data-section="files"]')

    def go(path):
        page.fill("#path", path)
        page.click("#go")
        page.wait_for_function("p => document.getElementById('path').value === p && document.querySelector('.file-row')", arg=path)
        page.wait_for_timeout(300)

    go(T + "/a")
    pick(page, "one")
    page.click("#copy")
    check(page.is_enabled("#clear-clipboard"), "something waits to be pasted")
    settings("Send to folder")
    check(call("api/settings/prefs")["copy_mode"] == "folder" and shown(page) == WANT["folder"], "Send to folder works at once")
    check(page.is_disabled("#clear-clipboard"), "nothing waits out of sight")
    page.fill("#target-path", T + "/b")
    if page.is_disabled("#copy-target"):
        pick(page, "one")
    page.click("#copy-target")
    check(idle(page, ["one"], T + "/b"), "copied to the folder", names(T + "/b"))
    settings("Copy & paste")
    check(call("api/settings/prefs")["copy_mode"] == "paste" and shown(page) == WANT["paste"], "Copy & paste works at once")
    go(T + "/a")
    pick(page, "two")
    page.click("#move")
    go(T + "/b")
    page.click("#paste")
    check(idle(page, ["one", "two"], T + "/b") and names(T + "/a") == ["one", "three"], "moved by Copy & paste", names(T + "/b"))
    # The server refuses: the old choice comes back.
    page.route("**/api/settings/prefs?*", lambda r: r.fulfill(status=500, content_type="application/json", body='{"ok":false,"error":"no"}'))
    page.route("**/api/settings/prefs", lambda r: r.fulfill(status=500, content_type="application/json", body='{"ok":false,"error":"no"}') if r.request.method == "POST" else r.continue_())
    page.click('#sections [data-section="settings"]')
    page.wait_for_selector("#sx-on-fan")
    page.wait_for_timeout(300)
    page.click('.sx-chips button:text-is("Both")')
    page.wait_for_timeout(400)
    picked = page.evaluate("() => document.querySelector('[aria-label=\"Copy and move\"] [aria-pressed=\"true\"]').innerText")
    check(picked == "Copy & paste" and page.evaluate("() => window.BFCopy") == "paste", "a refused change goes back", picked)
    check(not [e for e in errors if "500" not in str(e)], "no page errors", errors)
finally:
    browser.close()
    pw.stop()
    choose("both")
    call("api/fs/delete", urllib.parse.urlencode({"path": T, "recursive": "1"}).encode())
print("failures:", failures)
sys.exit(bool(failures))
