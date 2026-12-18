"""Browser checks for the 0.5.0 sections against the host server (ui-env).

For each viewport: page loads without script errors; each section opens from the
top bar, renders its main content, passes axe (WCAG 2.1 AA) and has no horizontal
overflow; L2/R2 on a controller cycles sections and the D-pad moves focus inside
one; Files keeps its own rows and controller behavior.
Usage: python scripts/host/ui_sections.py [OUT_DIR]
"""
import json
import sys
import urllib.parse
import urllib.request
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ui_harness import PAD, URL, VIEWPORTS, overflow, report, run_axe, session  # noqa: E402

OUT = Path(sys.argv[1] if len(sys.argv) > 1 else "ui-sections-out")
OUT.mkdir(parents=True, exist_ok=True)

# What each section must show once loaded (text that only real data produces).
EXPECT = {
    "packages": "Fixture Shooter",
    "payloads": "Library",
    "storage": "Console storage",
    "settings": "Fan target",
}

results, failures = {}, []


def check(name, ok, detail=""):
    if not ok:
        failures.append(f"{name}: {detail}")
    return ok


def selected(page):
    return page.eval_on_selector('#sections [aria-selected="true"]', "b => b.dataset.section")


for vp in VIEWPORTS:
    pw, browser, page, errors = session(vp)
    vname = vp[0]
    res = results[vname] = {}
    try:
        page.on("dialog", lambda d: d.dismiss())
        page.goto(URL, wait_until="load")
        page.wait_for_selector("#list .file-row, #list [role=row]", timeout=10000)
        check(f"{vname} files default", selected(page) == "files", selected(page))
        for sec, text in EXPECT.items():
            page.click(f'#sections [data-section="{sec}"]')
            page.wait_for_function("t => document.getElementById('section-host').innerText.includes(t)",
                                   arg=text, timeout=10000)
            time.sleep(0.4)
            check(f"{vname} {sec} shell hidden", page.is_hidden("main.shell"))
            v = run_axe(page)
            o = overflow(page)
            check(f"{vname} {sec} axe", not v, v)
            check(f"{vname} {sec} overflow", not o, o)
            if page.viewport_size["width"] > 760:
                sh = page.evaluate("document.scrollingElement.scrollHeight - window.innerHeight")
                check(f"{vname} {sec} page does not scroll", sh <= 2, sh)
            page.screenshot(path=str(OUT / f"{vname}-{sec}.png"))
            res[sec] = {"axe": len(v), "overflow": o}
        # Payloads sub-tabs render their data.
        page.click('#sections [data-section="payloads"]')
        page.click('.sx-tabs button:has-text("GitHub")')
        page.wait_for_selector('[aria-label="Repository"]')
        if not page.query_selector('[aria-label="Repository"] button[data-key="fixture/payloads"]'):
            page.fill('input[aria-label="Add a repository"]', "fixture/payloads")
            page.click('.sx-form button:has-text("Add")')
        else:
            page.click('[aria-label="Repository"] button[data-key="fixture/payloads"]')
        for tab, text in [("GitHub", "Release v1.1.0"), ("Catalog", "Says hello"),
                          ("Running", "Loader / service"), ("Autoload", "Run this list when BFpilot starts")]:
            page.click(f'.sx-tabs button:has-text("{tab}")')
            page.wait_for_function("t => document.getElementById('section-host').innerText.includes(t)",
                                   arg=text, timeout=10000)
            time.sleep(0.3)
            v = run_axe(page)
            o = overflow(page)
            check(f"{vname} payloads/{tab} axe", not v, v)
            check(f"{vname} payloads/{tab} overflow", not o, o)
            page.screenshot(path=str(OUT / f"{vname}-payloads-{tab.lower()}.png"))
            res["payloads/" + tab] = {"axe": len(v), "overflow": o}
        # Autoload: a status line only when a run has something to say.
        check(f"{vname} autoload quiet when nothing ran", page.query_selector("#sx-al-status") is None)
        runs = {"countdown": "Autoload starts in 4 s", "running": "Autoload is running", "done": "Autoload finished",
                "cancelled": "Autoload was cancelled", "skipped": "Autoload already ran", "failed": "Autoload could not run"}
        for state, want in runs.items():
            def answer(route, _request, state=state):
                j = route.fetch().json()
                j["run"].update(state=state, countdown_ms=3500, message="",
                                items=[{"name": "hello.elf", "status": "sent", "message": ""}])
                route.fulfill(json=j)
            page.route("**/api/payloads/autoload", answer)
            try:
                page.wait_for_function("t => (document.querySelector('#sx-al-status strong') || {}).innerText === t",
                                       arg=want, timeout=5000)
                shown = "hello.elf: sent to loader" in page.inner_text("#sx-al-status")
            except Exception:
                shown = False
            check(f"{vname} autoload text: {want}", shown)
            if state == "done":
                page.screenshot(path=str(OUT / f"{vname}-autoload-done.png"))
            page.unroute("**/api/payloads/autoload")
        # Settings: the GitHub-only DNS switch saves and can be turned back off.
        page.click('#sections [data-section="settings"]')
        page.wait_for_selector('#sx-gh-dns')
        api = urllib.parse.urljoin(URL, "/api/settings/system")
        state = lambda: json.loads(urllib.request.urlopen(api).read())["github_dns"]["enabled"]
        page.check('#sx-gh-dns')
        time.sleep(0.6)
        on = state()
        page.uncheck('#sx-gh-dns')
        time.sleep(0.6)
        check(f"{vname} github-dns switch", on is True and state() is False, (on, state()))
        # Controller: R2 from Settings wraps to Files, L2 goes back.
        page.click('#sections [data-section="settings"]')
        page.wait_for_function("() => document.getElementById('section-host').innerText.includes('Fan target')")
        page.evaluate(f"window.__pad.press({PAD['r2']})"); time.sleep(0.4)
        check(f"{vname} R2 wraps to files", selected(page) == "files", selected(page))
        check(f"{vname} files visible", page.is_visible("main.shell"))
        page.evaluate(f"window.__pad.press({PAD['r2']})"); time.sleep(0.8)
        check(f"{vname} R2 to packages", selected(page) == "packages", selected(page))
        page.evaluate(f"window.__pad.press({PAD['l2']})"); time.sleep(0.4)
        check(f"{vname} L2 back to files", selected(page) == "files", selected(page))
        # D-pad inside a section moves focus between its controls.
        page.evaluate(f"window.__pad.press({PAD['l2']})"); time.sleep(1.0)
        check(f"{vname} L2 wraps to settings", selected(page) == "settings", selected(page))
        before = page.evaluate("document.activeElement && document.activeElement.outerHTML.slice(0,80)")
        page.evaluate(f"window.__pad.press({PAD['down']})"); time.sleep(0.3)
        after = page.evaluate("document.activeElement && document.activeElement.outerHTML.slice(0,80)")
        check(f"{vname} dpad moves focus", before != after, f"{before} -> {after}")
        # The PS5 browser sends L2/R2 as F7/F8 (keyCode 118/119) and the D-pad as arrows.
        if vname.startswith("ps5"):
            page.keyboard.press("F8"); time.sleep(0.8)
            check(f"{vname} F8 (R2 key) to files", selected(page) == "files", selected(page))
            page.keyboard.press("F7"); time.sleep(0.8)
            check(f"{vname} F7 (L2 key) back to settings", selected(page) == "settings", selected(page))
            # The tabs are mirrored in Arabic. Both input paths follow their visible direction.
            page.click('#sx-language [data-key="ar"]')
            page.wait_for_selector('html[dir="rtl"] #sx-language [data-key="ar"][aria-pressed="true"]')
            for trigger, expected in (("r2", "storage"), ("l2", "settings"), ("F7", "files"),
                                      ("F8", "settings")):
                if trigger in PAD:
                    page.evaluate("button => window.__pad.press(button)", PAD[trigger])
                else:
                    page.keyboard.press(trigger)
                page.wait_for_timeout(400)
                check(f"{vname} Arabic {trigger} to {expected}", selected(page) == expected, selected(page))
            page.click('#sx-language [data-key="en"]')
            page.wait_for_selector('html[dir="ltr"] #sx-language [data-key="en"][aria-pressed="true"]')
            page.keyboard.press("F8")
            page.wait_for_timeout(400)
            check(f"{vname} English R2 restored", selected(page) == "files", selected(page))
            page.click('#sections [data-section="storage"]')
            page.wait_for_selector('.sx-nav [data-view="titles"]')
            page.focus('.sx-nav [data-view="overview"]')
            page.keyboard.press("ArrowDown"); time.sleep(0.2)
            check(f"{vname} arrow down moves in the view list",
                  page.evaluate("document.activeElement.dataset.view") == "titles")
            page.keyboard.press("Enter"); time.sleep(0.8)
            page.keyboard.press("ArrowRight"); time.sleep(0.2)
            check(f"{vname} arrow right enters the view",
                  page.evaluate("!!document.activeElement.closest('.sx-pane')"),
                  page.evaluate("document.activeElement.outerHTML.slice(0,80)"))
            page.screenshot(path=str(OUT / f"{vname}-storage-titles.png"))
        # Storage discovers drives on entry. Selection still requires an explicit click.
        asked = []
        drives = {"ok": True, "failed": 0, "drives": [{"path": "/dev/da0", "partition": 2, "size": 1000204886016}]}
        page.route("**/api/fs/ntfs/**", lambda r: (asked.append(r.request.url), r.fulfill(
            status=200 if "drives" in r.request.url else 503, json=drives if "drives" in r.request.url
            else {"ok": False, "error": "The drive could not be read"}))[0])
        page.click('#sections [data-section="storage"]')
        page.click('.sx-nav [data-view="overview"]')
        page.wait_for_selector("text=Look for NTFS drives")
        page.wait_for_selector('.sx-row:has-text("NTFS drive 1")')
        check(f"{vname} discovery does not select a volume",
              asked and all(url.endswith("/ntfs/drives") for url in asked), asked)
        with page.expect_response("**/api/fs/ntfs/drives"):
            page.click("text=Look for NTFS drives")
        page.wait_for_selector('.sx-row:has-text("NTFS drive 1")')
        page.locator('.sx-row:has-text("NTFS drive 1")').scroll_into_view_if_needed()
        page.screenshot(path=str(OUT / f"{vname}-storage-ntfs.png"))
        page.click('.sx-row:has-text("NTFS drive 1") button.primary')
        page.wait_for_function("() => /could not be read/.test(document.getElementById('toast').textContent)")
        check(f"{vname} opens the chosen partition", "partition=2" in asked[-1] and "writable=0" in asked[-1], asked)
        check(f"{vname} no page errors", not errors, errors)
        res["errors"] = errors
    except Exception as exc:  # keep going to the next viewport
        failures.append(f"{vname}: {exc}")
        page.screenshot(path=str(OUT / f"{vname}-failure.png"))
    finally:
        browser.close()
        pw.stop()

# Files: "Add to Payloads" copies the selected payload into the library.
pw, browser, page, errors = session(VIEWPORTS[3])
try:
    page.on("dialog", lambda d: d.accept())   # replace when the name exists
    page.goto(URL + "?path=/data/test/payload-src", wait_until="networkidle")
    page.fill("#path", "/data/test/payload-src")
    page.click("#go")
    page.wait_for_selector('input[aria-label="Select receipt.elf"]', timeout=10000)
    page.check('input[aria-label="Select receipt.elf"]')
    page.wait_for_selector("#add-payload:not([hidden])", timeout=5000)
    page.click("#add-payload")
    page.wait_for_function("() => /Added to Payloads/.test(document.getElementById('toast').textContent)",
                           timeout=10000)
    page.check('input[aria-label="Select notes.txt"]')
    page.uncheck('input[aria-label="Select receipt.elf"]')
    time.sleep(0.3)
    check("files add hidden for text file", page.is_hidden("#add-payload"))
    lib = page.evaluate("fetch('/api/payloads/library').then(r => r.json())")
    names = [p["name"] for p in lib["payloads"]]
    check("files add in library", "receipt.elf" in names, names)
    check("files add no page errors", not errors, errors)
    results["files-add"] = {"library": names}
except Exception as exc:
    failures.append(f"files-add: {exc}")
    page.screenshot(path=str(OUT / "files-add-failure.png"))
finally:
    browser.close()
    pw.stop()

# Leaving a view while it still waits for the console must not leave its timer running.
pw, browser, page, errors = session(VIEWPORTS[1])
try:
    asked = []
    page.on("request", lambda r: asked.append(r.url.split("5905")[-1]) if "/api/" in r.url else None)
    def slow(route):
        time.sleep(0.6)
        route.continue_()
    page.goto(URL, wait_until="load")
    page.wait_for_selector("#list .file-row, #list [role=row]", timeout=10000)
    page.route("**/api/system/processes*", slow)
    page.route("**/api/settings/system", slow)
    page.click('#sections [data-section="payloads"]')
    page.wait_for_selector('#section-host [data-view="running"]')
    page.evaluate("""() => { const open = (s) => document.querySelector(`#sections [data-section="${s}"]`).click();
      document.querySelector('#section-host [data-view="running"]').click();
      setTimeout(() => open('settings'), 60); setTimeout(() => open('storage'), 120); }""")
    page.wait_for_timeout(3500)
    asked.clear()
    page.wait_for_timeout(7000)
    left = [a for a in asked if "processes" in a or "/settings/system" in a or "payloads/job" in a]
    check("no timers left from closed sections", not left, left)
    check("storage stayed open", selected(page) == "storage" and
          page.query_selector('#section-host [data-view="titles"]') is not None)
    check("section switch no page errors", not errors, errors)
except Exception as exc:
    failures.append(f"section-switch: {exc}")
finally:
    browser.close()
    pw.stop()

results["failures"] = failures
report(results, OUT / "results.json")
print("FAILURES:", len(failures))
sys.exit(1 if failures else 0)
