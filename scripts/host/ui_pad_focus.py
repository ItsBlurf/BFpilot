"""The D-pad keeps moving the Files list after the cursor clicked a toolbar button,
a Places entry or a checkbox; typing places keep the arrows; Enter and Space still
act on the focused button.

Usage: python scripts/host/ui_pad_focus.py   (against ui-env)
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ui_harness import PAD, URL, VIEWPORTS, session  # noqa: E402

failures = 0


def check(ok, label, detail: object = ""):
    global failures
    if not ok:
        failures += 1
        print("FAIL", label, detail, flush=True)


for view in [v for v in VIEWPORTS if v[0] in ("ps5-tv", "ps5-720")]:
    tag = view[0]
    pw, browser, page, errors = session(view, True)
    page.goto(URL)
    page.wait_for_selector(".file-row")
    page.wait_for_timeout(500)
    idx = lambda: page.evaluate("Number(document.querySelector('.file-row.gamepad-focus')?.dataset.index)")
    ticked = lambda: page.evaluate("document.querySelectorAll('.row-checkbox:checked').length")

    def pad(button, wait=250):
        page.evaluate(f"window.__pad.press({PAD[button]})")
        page.wait_for_timeout(wait)

    def moves_after(label, action):
        action()
        page.wait_for_timeout(700)
        a = idx()
        last = page.evaluate("document.querySelectorAll('.file-row').length") - 1
        pad("up" if a >= last else "down")  # the last row can only move up
        b = idx()
        check(b == (a - 1 if a >= last else a + 1), f"{tag}: D-pad moves the list after {label}",
              (a, b, last, page.evaluate("document.activeElement.id || document.activeElement.className")))

    moves_after("the page opened", lambda: None)
    moves_after("a Places entry", lambda: page.click(".rail-list button:has-text('Data')"))
    moves_after("Go", lambda: (page.fill("#path", "/data"), page.click("#go")))
    moves_after("Refresh", lambda: page.click("#refresh"))
    moves_after("a ticked checkbox", lambda: page.locator(".file-row input[type=checkbox]").nth(2).check())
    moves_after("More and Escape", lambda: (page.click("#more-menu summary"), page.keyboard.press("Escape")))
    moves_after("the Places fold button", lambda: page.click("#rail-toggle"))
    # While More is open the D-pad belongs to the menu, not the list behind it.
    page.click("#more-menu summary")
    a = idx()
    pad("down" if a == 0 else "up")
    check(idx() == a, f"{tag}: the list stays put while More is open", (a, idx()))
    page.keyboard.press("Escape")
    page.click("#rail-toggle")
    page.wait_for_timeout(400)
    # Square ticks the highlighted row while a toolbar button has the focus.
    page.click("#clear-selection") if page.is_visible("#clear-selection") else None
    page.click("#refresh")
    page.wait_for_timeout(600)
    pad("down")
    before = ticked()
    pad("square")
    check(ticked() == before + 1, f"{tag}: Square ticks the row after Refresh", (before, ticked()))
    # Keyboard: Space on a focused button presses that button, not the row.
    page.click("#clear-selection")
    page.wait_for_timeout(300)
    page.focus("#refresh")
    page.keyboard.press("Space")
    page.wait_for_timeout(400)
    check(ticked() == 0, f"{tag}: Space on a focused button does not tick a row", ticked())
    # Enter on Go opens the typed path, not the highlighted row.
    page.fill("#path", "/data/pkg")
    page.focus("#go")
    page.keyboard.press("Enter")
    page.wait_for_timeout(900)
    check(page.input_value("#path") == "/data/pkg" and page.locator('.file-row:has-text("Fixture Data Game.pkg")').count() == 1,
          f"{tag}: Enter on Go opens the typed path", page.input_value("#path"))
    # Typing in the path box: arrows stay in the box.
    page.click("#path")
    a = idx()
    page.keyboard.press("ArrowDown")
    pad("down")
    check(idx() == a, f"{tag}: arrows and D-pad leave the list alone while typing a path", (a, idx()))
    check(not errors, f"{tag}: no page errors", errors)
    browser.close()
    pw.stop()
print(f"{failures} failures")
sys.exit(1 if failures else 0)
