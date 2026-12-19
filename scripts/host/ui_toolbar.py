"""Files toolbar and Places: one calm line, and a Places panel that folds away.

With a selection, its buttons take the place of the create buttons on the same
line; what does not fit waits in More. Places folds to a strip (a line on
phones) and stays folded after a reload.

Usage: python scripts/host/ui_toolbar.py [SCREENSHOT_FOLDER]   (against ui-env)
"""
import json
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ui_harness import URL, VIEWPORTS, run_axe, session  # noqa: E402

failures = 0
shots = Path(sys.argv[1]) if len(sys.argv) > 1 else None
T = "/data/ui-toolbar"
FILES = {"notes.txt": 40, "run.elf": 64, "game.pkg": 128, "pack.zip": 22, "photo.png": 32}


def check(ok, label, detail: object = ""):
    global failures
    if not ok:
        failures += 1
        print("FAIL", label, detail, flush=True)


def call(route, data=None, **args):
    url = URL + route + ("?" + urllib.parse.urlencode(args) if args else "")
    req = urllib.request.Request(url, data=data, headers={"X-BFpilot-Action": "extras"})
    return json.loads(urllib.request.urlopen(req).read() or b"{}")


def setup():
    for path in (T, T + "/Saves"):
        try:
            call("api/fs/mkdir", path=path)
        except Exception:
            pass
    for name, size in FILES.items():
        req = urllib.request.Request(URL + "api/fs/upload?" + urllib.parse.urlencode({"path": T, "filename": name}),
                                     data=bytes(size), method="POST")
        try:
            urllib.request.urlopen(req).read()
        except urllib.error.HTTPError:
            pass  # already there from an earlier run


LINE = """() => {
  const bar = document.getElementById('actions'), more = document.getElementById('more-menu');
  const filter = document.getElementById('folder-filter-tools');
  const items = [...bar.querySelectorAll('button, select, summary, .folder-filter')].filter(n => n.offsetParent && !n.closest('#more-panel'));
  const phone = document.documentElement.classList.contains('w-small');
  const off = items.filter(n => !(phone && filter.contains(n)) && Math.abs(n.getBoundingClientRect().top - more.getBoundingClientRect().top) > 3);
  const r = bar.getBoundingClientRect();
  const outside = items.filter(n => { const b = n.getBoundingClientRect(); return b.right > r.right + 1 || b.left < r.left - 1; });
  return {off: off.map(n => n.id || n.className), outside: outside.map(n => n.id || n.tagName),
          wide: bar.scrollWidth - bar.clientWidth, height: Math.round(r.height),
          list: Math.round(document.getElementById('list').getBoundingClientRect().top - r.top),
          bar: items.filter(n => n.tagName === 'BUTTON' || n.tagName === 'SELECT').map(n => n.id).filter(Boolean),
          more: [...document.querySelectorAll('#more-panel button, #more-panel select')].filter(n => !n.hidden && !n.closest('[hidden]')).map(n => n.id)};
}"""

WANT = {  # what a selection must offer, in the line or in More
    "Saves": ["clear-selection", "open-folder", "rename", "download", "delete", "save-folder-shortcut", "chmod"],
    "notes.txt": ["clear-selection", "edit-file", "rename", "download", "delete"],
    "run.elf": ["clear-selection", "load-payload", "rename", "download", "delete", "add-payload"],
    "game.pkg": ["clear-selection", "install-pkg", "pkg-info", "rename", "download", "delete"],
    "pack.zip": ["clear-selection", "extract", "rename", "download", "delete"],
    "notes.txt+run.elf": ["clear-selection", "download", "download-mode", "delete"],
}


def select(page, names):
    page.evaluate("document.getElementById('clear-selection').offsetParent && document.getElementById('clear-selection').click()")
    for name in names.split("+"):
        page.locator(f'.file-row:has-text("{name}") input[type=checkbox]').first.check()
    page.wait_for_timeout(80)


setup()
call("api/settings/prefs", b"", text_size="normal")
for view in VIEWPORTS:
    for size in ("normal", "xlarge"):
        tag = f"{view[0]} {size}"
        pw, browser, page, errors = session(view, False)
        page.add_init_script(f"""localStorage.setItem('bfpilot:text-size:v1', '{size}');
          if (!sessionStorage.getItem('ui-toolbar')) {{ sessionStorage.setItem('ui-toolbar', '1'); localStorage.removeItem('bfpilot:places:v1'); }}""")
        page.goto(URL)
        page.wait_for_selector(".file-row")
        page.fill("#path", T)
        page.click("#go")
        page.wait_for_selector('.file-row:has-text("photo.png")')
        page.wait_for_timeout(150)
        idle = page.evaluate(LINE)
        check(not idle["off"] and not idle["outside"] and idle["wide"] <= 1, tag + " toolbar is one line", idle)
        check("new-folder" in idle["bar"] + idle["more"] and "upload-files" in idle["bar"] + idle["more"], tag + " create buttons reachable", idle)
        for names, want in WANT.items():
            select(page, names)
            got = page.evaluate(LINE)
            check(not got["off"] and not got["outside"] and got["wide"] <= 1, f"{tag} {names}: one line", got)
            check(got["height"] == idle["height"] and got["list"] == idle["list"], f"{tag} {names}: the list does not move",
                  (idle["height"], got["height"], idle["list"], got["list"]))
            reach = got["bar"] + got["more"]
            check(all(w in reach for w in want), f"{tag} {names}: every action reachable", [w for w in want if w not in reach])
            check("new-folder" not in got["bar"], f"{tag} {names}: create buttons give way", got["bar"])
            check(got["bar"][:1] == ["clear-selection"], f"{tag} {names}: count first", got["bar"])
            if shots and size == "normal" and names in ("game.pkg", "notes.txt+run.elf"):
                page.screenshot(path=str(shots / f"{view[0]}-{names.replace('+', '-')}.png"))
        # A button that waits in More still works: open the menu and use it.
        select(page, "notes.txt")
        moved = page.evaluate(LINE)["more"]
        if "rename" in moved:
            page.click("#more-menu summary")
            page.once("dialog", lambda d: d.dismiss())
            page.click("#rename")
            page.wait_for_timeout(100)
            check(not page.evaluate("document.getElementById('more-menu').open"), tag + " More closes after a choice")
        page.click("#more-menu summary")
        check(page.evaluate("document.getElementById('more-menu').open"), tag + " More opens")
        page.mouse.click(5, 5)
        check(not page.evaluate("document.getElementById('more-menu').open"), tag + " More closes on a click elsewhere")
        page.click("#more-menu summary")
        page.keyboard.press("Escape")
        check(not page.evaluate("document.getElementById('more-menu').open"), tag + " More closes on Escape")
        page.click("#clear-selection")
        page.wait_for_timeout(80)
        back = page.evaluate(LINE)
        check("clear-selection" not in back["bar"] and "new-folder" in back["bar"] + back["more"] and
              page.evaluate("document.querySelectorAll('.row-checkbox:checked').length") == 0, tag + " the count clears the selection", back)
        # Text size changed in another section: back in Files it still fits.
        if size == "normal":
            select(page, "game.pkg")
            page.click('#sections [data-section="settings"]')
            page.evaluate("window.BFText.set('xlarge')")
            page.click('#sections [data-section="files"]')
            page.wait_for_timeout(150)
            big = page.evaluate(LINE)
            check(not big["off"] and not big["outside"] and big["wide"] <= 1, tag + " one line after a text size change", big)
            page.evaluate("window.BFText.set('normal')")
            page.wait_for_timeout(100)
            page.click("#clear-selection")
        # On compact screens, first open the initially folded shortcuts.
        if page.get_attribute("#rail-toggle", "aria-expanded") == "false":
            page.click("#rail-toggle")
            page.wait_for_timeout(400)
        # Places folds away and stays folded.
        before = page.evaluate("document.querySelector('.browser').getBoundingClientRect().width")
        list_top = page.evaluate("document.getElementById('list').getBoundingClientRect().top + window.scrollY")
        page.click("#rail-toggle")
        page.wait_for_timeout(400)
        folded = page.evaluate("""() => ({cls: document.documentElement.classList.contains('places-closed'),
          rail: document.querySelector('.rail').getBoundingClientRect(), places: !!document.getElementById('places').offsetParent,
          browser: document.querySelector('.browser').getBoundingClientRect().width,
          expanded: document.getElementById('rail-toggle').getAttribute('aria-expanded'),
          list: document.getElementById('list').getBoundingClientRect().top + window.scrollY})""")
        phone = page.evaluate("document.documentElement.classList.contains('w-small')")
        check(folded["cls"] and not folded["places"] and folded["expanded"] == "false", tag + " Places folds", folded)
        if phone:
            check(folded["rail"]["height"] < 60 and folded["list"] < list_top - 100, tag + " folded Places is one short line on a phone", folded)
        else:
            check(folded["rail"]["width"] < 60 and folded["browser"] > before + 80, tag + " folded Places gives Files the room", (before, folded))
        line = page.evaluate(LINE)
        check(not line["off"] and not line["outside"], tag + " toolbar still one line with Places folded", line)
        if shots and size == "normal":
            page.screenshot(path=str(shots / f"{view[0]}-places-folded.png"))
        page.reload()
        page.wait_for_selector(".file-row")
        check(page.evaluate("document.documentElement.classList.contains('places-closed') && document.getElementById('rail-toggle').getAttribute('aria-expanded') === 'false'"),
              tag + " Places stays folded after a reload")
        if view[0] == "desktop" and size == "normal":
            page.fill("#path", T)
            page.click("#go")
            page.wait_for_selector('.file-row:has-text("photo.png")')
            select(page, "game.pkg")
            bad = run_axe(page)
            check(not bad, "accessibility with a selection and Places folded", bad)
        page.click("#rail-toggle")
        page.wait_for_timeout(400)
        check(page.evaluate("!!document.getElementById('places').offsetParent && localStorage.getItem('bfpilot:places:v1') === 'open'"),
              tag + " Places opens again")
        check(not errors, tag + " no page errors", errors)
        browser.close()
        pw.stop()
call("api/settings/prefs", b"", text_size="normal")
print(f"{failures} failures")
sys.exit(1 if failures else 0)
