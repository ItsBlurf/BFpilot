"""Settings page: even columns, no second scrollbar, and every control by D-pad.

Usage: python scripts/host/ui_settings.py   (against ui-env)
"""
import json
import sys
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ui_harness import URL, VIEWPORTS, session  # noqa: E402

failures = 0


def check(ok, label, detail=""):
    global failures
    if not ok:
        failures += 1
        print("FAIL", label, detail, flush=True)


def system():
    return json.loads(urllib.request.urlopen(URL + "api/settings/system").read())["fan"]


for view in VIEWPORTS[:3]:
    name = view[0]
    pw, browser, page, errors = session(view, False)
    page.on("dialog", lambda d: d.accept())
    page.goto(URL)
    page.click('#sections [data-section="settings"]')
    page.wait_for_selector("#sx-fan-target")
    page.wait_for_timeout(300)
    box = page.evaluate("""() => [...document.querySelectorAll('.sx-set .sx-panel')].map(p => {
        const r = p.getBoundingClientRect(); return [r.left, r.top, r.width, r.bottom].map(Math.round); })""")
    general, features, fan, console = box
    check(abs(general[2] - fan[2]) <= 1 and fan[2] == console[2] and general[2] == features[2] and
          fan[0] == console[0] and general[0] == features[0], name + " equal widths", box)
    check(general[1] == fan[1] and abs(features[3] - console[3]) <= 1, name + " columns start and end together", box)
    ends = page.evaluate("""() => [...document.querySelectorAll('.sx-set .sx-panel')].map(p =>
        new Set([...p.querySelectorAll(':scope > .sx-opt > .sx-acts')].map(a => Math.round(a.getBoundingClientRect().right))).size)""")
    check(all(n <= 1 for n in ends), name + " controls line up", ends)
    made = page.evaluate("() => [...document.querySelectorAll('.sx-two .sx-opt')].map(o => [o.querySelector('label').textContent, o.querySelector('.sx-note').textContent, o.querySelector('.sx-note').scrollWidth <= o.querySelector('.sx-main').clientWidth])")
    check(made == [["Packages", "Inspired by ItsPLK", True], ["Payloads", "Inspired by ItsPLK", True], ["Storage", "Inspired by igorwojda", True],
                   ["Temperature and fan", "Inspired by drakmor", True]], name + " features name their creators", made)
    out = page.evaluate("""() => [...document.querySelectorAll('.sx-set .sx-opt')].filter(o => {
        const a = o.getBoundingClientRect(), b = o.closest('.sx-panel').getBoundingClientRect(); return a.bottom > b.bottom || a.right > b.right; }).map(o => o.innerText)""")
    check(not out, name + " options stay inside their box", out)
    check(page.inner_text(".sx-set h3 .sx-thanks") == "Like this feature? Support drakmor: donation options on github.com/drakmor.", name + " thanks in the fan box")
    about = page.inner_text(".sx-set .sx-col:last-child .sx-panel:last-child")
    check("Payload Manager" not in about and "GitHub downloads" not in about and "consider supporting me" in about and "paypal.me/nblurf" in about,
          name + " Console notice: no Payload Manager+, a support line", about)
    if name == "ps5-tv":
        # GitHub-only DNS adds a line when it was used.
        page.evaluate("() => { document.getElementById('sx-gh-dns-last').textContent = 'Last lookup: itsplk.github.io: 185.199.108.153 (1.1.1.1)'; }")
        check(page.evaluate("() => { const s = document.querySelector('.sx-scroll'); return s.scrollHeight <= s.clientHeight; }"),
              name + " fits without scrolling")
    # The drive list arrives late and makes the top bar taller: still one scrollbar at most.
    page.evaluate("() => { const d = document.createElement('div'); d.style.height = '60px'; document.querySelector('header.top').append(d); }")
    page.wait_for_timeout(200)
    extra = page.evaluate("() => document.scrollingElement.scrollHeight - innerHeight")
    check(extra <= 0, name + " page has no second scrollbar", extra)
    # Arrow keys reach every control and never get stuck in the number.
    page.evaluate("() => document.querySelector('.sx-set button').focus()")
    ident = "() => { const a = document.activeElement; return a.id || a.getAttribute('aria-label') || a.innerText; }"
    seen = {page.evaluate(ident)}
    for key in ["ArrowDown"] * 7 + ["ArrowRight"] + ["ArrowUp"] * 5 + ["ArrowLeft"] * 3 + ["ArrowRight"] * 3 + ["ArrowDown"] * 3:
        page.keyboard.press(key)
        seen.add(page.evaluate(ident))
    want = {"Normal", "Deutsch", "Clipboard", "sx-resume", "sx-full", "sx-notify", "sx-gh-dns", "Clear saved download lists", "Lower", "sx-fan-target", "Higher", "Apply", "sx-fan-start", "Restore default"}
    check(want <= seen | {"Large", "Extra large"}, name + " D-pad reaches everything", want - seen)
    # Down walks through one box option by option.
    page.evaluate("() => document.querySelector('.sx-set button').focus()")
    order = []
    for _ in range(7):
        page.keyboard.press("ArrowDown")
        order.append(page.evaluate(ident))
    check(order == ["Deutsch", "Clipboard", "sx-resume", "sx-full", "sx-notify", "sx-gh-dns", "sx-on-payloads"], name + " Down skips nothing", order)
    page.keyboard.press("ArrowRight")
    # Language choices must be reachable without changing the language.
    page.focus('#sx-language [data-key=en]')
    languages = [page.evaluate(ident)]
    for _ in range(5):
        page.keyboard.press("ArrowRight")
        languages.append(page.evaluate(ident))
    check(languages == ["English", "Deutsch", "Français", "Italiano", "العربية", "فارسی"], name + " D-pad visits all languages", languages)
    # The fan: step, apply, also at start, restore.
    page.fill("#sx-fan-target", "80")
    page.click('[aria-label="Lower"]')
    check(page.input_value("#sx-fan-target") == "79", name + " minus lowers the target")
    page.click("text=Apply")
    page.wait_for_selector(".sx-badge.ok")
    now = system()
    check(now["target"] == 79 and now["guard"] == "guarding" and not now["apply_at_start"], name + " target applied", now)
    page.check("#sx-fan-start")
    page.wait_for_timeout(300)
    now = system()
    check(now["apply_at_start"] and now["target"] == 79, name + " also at start", now)
    page.click("text=Restore default")
    page.wait_for_selector(".sx-badge", state="detached")
    now = system()
    check(now["target"] == now["stock"] and now["guard"] == "off" and not now["enabled"], name + " default restored", now)
    page.wait_for_timeout(300)
    page.uncheck("#sx-fan-start")
    page.wait_for_timeout(300)
    now = system()
    check(not now["apply_at_start"] and not now["enabled"], name + " at start is off again", now)
    check(not errors, name + " no page errors", errors)
    browser.close()
    pw.stop()

print("failures:", failures)
sys.exit(bool(failures))
