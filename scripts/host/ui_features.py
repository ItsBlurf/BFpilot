"""Features box: every on/off combination, tabs, L2/R2, other devices, the fan box.

Usage: python scripts/host/ui_features.py [SCREENSHOT_FOLDER]   (against ui-env)
"""
import itertools
import json
import sys
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ui_harness import URL, VIEWPORTS, session  # noqa: E402

failures = 0
shots = Path(sys.argv[1]) if len(sys.argv) > 1 else None
NAMES = ["packages", "payloads", "storage", "fan"]


def check(ok, label, detail=""):
    global failures
    if not ok:
        failures += 1
        print("FAIL", label, detail, flush=True)


def post(path):
    req = urllib.request.Request(URL + path, method="POST", headers={"X-BFpilot-Action": "extras"})
    return json.loads(urllib.request.urlopen(req).read())


def get(path):
    return json.loads(urllib.request.urlopen(URL + path).read())


def setting(name, on):
    return post(f"api/settings/feature?name={name}&enabled={int(on)}")


def tabs(page):
    return page.evaluate("() => [...document.querySelectorAll('#sections [data-section]')].filter(b => b.offsetParent).map(b => b.dataset.section)")


def all_on():
    for name in NAMES:
        setting(name, 1)


all_on()
post("api/settings/prefs?text_size=normal")
# Every combination: the right tabs at once when the page opens, evenly spaced, and L2/R2 only visits those.
for view in (VIEWPORTS[0], VIEWPORTS[4]):
    pw, browser, page, errors = session(view, True)
    for on in itertools.product((1, 0), repeat=3):
        for name, value in zip(NAMES, on):
            setting(name, value)
        want = ["files"] + [n for n, v in zip(NAMES, on) if v] + ["settings"]
        page.goto(URL)
        page.wait_for_selector(".file-row")
        check(tabs(page) == want, f"{view[0]} {on} tabs", tabs(page))
        gaps = page.evaluate("""() => { const r = [...document.querySelectorAll('#sections [data-section]')].filter(b => b.offsetParent).map(b => b.getBoundingClientRect());
            return r.slice(1).filter((b, i) => Math.abs(b.top - r[i].top) < 2).map((b, i) => Math.round(b.left - r.filter(x => Math.abs(x.top - b.top) < 2 && x.left < b.left).pop().right)); }""")
        check(len(set(gaps)) <= 1, f"{view[0]} {on} no holes between tabs", gaps)
        if view[0] == "ps5-tv":
            seen = []
            for _ in want:
                page.evaluate("() => window.__pad.press(7)")
                page.wait_for_timeout(80)
                seen.append(page.evaluate("() => document.querySelector('#sections [aria-selected=\"true\"]').dataset.section"))
            check(seen == want[1:] + want[:1], f"{on} R2 order", seen)
    check(not errors, view[0] + " no page errors", errors)
    browser.close()
    pw.stop()
all_on()

pw, browser, page, errors = session(VIEWPORTS[0], True)
page.on("dialog", lambda d: (said.append(d.message), d.accept() if agree else d.dismiss()))
said, agree = [], True
page.goto(URL)
page.click('#sections [data-section="settings"]')
page.wait_for_selector("#sx-on-fan")
page.wait_for_timeout(300)
size = "() => [...document.querySelectorAll('.sx-set .sx-panel')].map(p => { const r = p.getBoundingClientRect(); return [r.left, r.top, r.width, r.height].map(Math.round); })"
before = page.evaluate(size)
top = page.evaluate("() => document.querySelector('header.top').offsetHeight")
for name in NAMES:
    page.uncheck("#sx-on-" + name)
    page.wait_for_function("n => !document.getElementById('sx-on-' + n).disabled && window.BFOff.includes(n)", arg=name)
page.wait_for_timeout(300)
if shots:
    page.screenshot(path=str(shots / "features-off.png"))
check(not said, "nothing to confirm when nothing is running", said)
check(tabs(page) == ["files", "settings"], "tabs leave at once", tabs(page))
check(page.evaluate(size) == before, "no box moves or changes size", page.evaluate(size))
check(page.evaluate("() => document.querySelector('header.top').offsetHeight") == top, "the top bar keeps its height")
facts = page.evaluate("() => [...document.querySelectorAll('.sx-facts.four dd')].map(d => d.textContent)")
check(facts == ["—"] * 4, "a dash for each sensor", facts)
check(page.evaluate("() => [...document.querySelectorAll('.off .sx-opt button, .off .sx-opt input')].every(b => b.disabled)")
      and page.locator(".off .sx-opt button").count() == 4, "fan controls are grey")
check(page.is_disabled("#sx-gh-dns"), "GitHub-only DNS is grey without Payloads")
check(page.evaluate("() => document.activeElement.id") == "sx-on-fan", "focus stays on the switch")
page.reload()
page.click('#sections [data-section="settings"]')
page.wait_for_selector("#sx-on-fan")
page.wait_for_timeout(300)
check([page.is_checked("#sx-on-" + n) for n in NAMES] == [False] * 4, "remembered after a reload")
page.evaluate("() => document.querySelector('.sx-set button').focus()")
reached = set()
for key in ["ArrowDown"] * 8 + ["ArrowLeft", "ArrowUp", "ArrowRight"] + ["ArrowUp"] * 8 + ["ArrowRight"] * 4:
    page.keyboard.press(key)
    reached.add(page.evaluate("() => document.activeElement.id"))
check({"sx-on-" + n for n in NAMES} <= reached, "D-pad reaches all switches", reached)
check("sx-fan-target" not in reached, "D-pad skips the grey fan controls", reached)
for name in NAMES:
    page.check("#sx-on-" + name)
    page.wait_for_function("n => !document.getElementById('sx-on-' + n).disabled && !window.BFOff.includes(n)", arg=name)
page.wait_for_timeout(300)
check(tabs(page) == ["files", "packages", "payloads", "storage", "settings"], "tabs return in their places", tabs(page))
facts = page.evaluate("() => [...document.querySelectorAll('.sx-facts.four dd')].map(d => d.textContent)")
check("—" not in facts, "sensors are back", facts)
check(not page.is_disabled("#sx-fan-target") and not page.is_disabled("#sx-gh-dns"), "controls work again")

# The fan is controlled: asked first, and the console's own value comes back.
page.fill("#sx-fan-target", "75")
page.click("text=Apply")
page.wait_for_selector(".sx-badge.ok")
said.clear()
agree = False
page.click("#sx-on-fan")
page.wait_for_timeout(400)
check(len(said) == 1 and page.is_checked("#sx-on-fan") and get("api/settings/system")["fan"]["target"] == 75, "Cancel keeps the fan control", said)
agree = True
page.click("#sx-on-fan")
page.wait_for_function("() => window.BFOff.includes('fan')")
check(not page.is_checked("#sx-on-fan"), "fan feature off")
setting("fan", 1)
fan = get("api/settings/system")["fan"]
check(fan["target"] == fan["stock"] and not fan["enabled"] and fan["guard"] == "off", "console fan value is back", fan)

# Another device turns it off while its section is open here.
page.reload()
page.click('#sections [data-section="packages"]')
page.wait_for_selector(".sx-page")
setting("packages", 0)
page.evaluate("() => window.BF.api('/api/packages/list').catch(() => {})")
page.wait_for_timeout(300)
check(page.evaluate("() => document.querySelector('#sections [aria-selected=\"true\"]').dataset.section") == "files"
      and "packages" not in tabs(page), "another device turned it off: back to Files")
page.goto(URL + "?fullscreen=1&view=packages")
page.wait_for_selector(".file-row")
page.wait_for_timeout(300)
check(page.evaluate("() => document.querySelector('#sections [aria-selected=\"true\"]').dataset.section") == "files", "a saved view that is off opens Files")
check(not [e for e in errors if "403" not in str(e)], "no page errors", errors)
browser.close()
pw.stop()
all_on()
print("failures", failures)
sys.exit(1 if failures else 0)
