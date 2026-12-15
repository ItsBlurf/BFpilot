"""The thank-you line in Packages, Payloads, Storage and the fan box: seen without scrolling, a link except on the PS5.

Usage: python scripts/host/ui_thanks.py [SCREENSHOT_FOLDER]   (against ui-env)
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ui_harness import URL, VIEWPORTS, session  # noqa: E402

failures = 0
shots = Path(sys.argv[1]) if len(sys.argv) > 1 else None
WHO = {"packages": ("ItsPLK", "https://github.com/itsPLK/ps5-pkg-manager/blob/main/DONATE.md"),
       "payloads": ("ItsPLK", "https://github.com/itsPLK/ps5-payload-manager/blob/main/DONATE.md"),
       "storage": ("igorwojda", "https://github.com/igorwojda/ps5-disk-space-analyzer"),
       "settings": ("drakmor", "https://github.com/drakmor/fan_target")}


def check(ok, label, detail=""):
    global failures
    if not ok:
        failures += 1
        print("FAIL", label, detail, flush=True)


for view in VIEWPORTS:
    for size in ("normal", "xlarge"):
        pw, browser, page, errors = session(view, False)
        page.goto(URL)
        page.wait_for_selector(".file-row")
        page.wait_for_timeout(400)  # the saved size of the PS5 arrives first
        page.evaluate("s => window.BFText.set(s)", size)
        for section, (name, href) in WHO.items():
            label = f"{view[0]} {size} {section}"
            page.click(f'#sections [data-section="{section}"]')
            page.wait_for_selector(".sx-thanks")
            page.wait_for_timeout(500)
            got = page.evaluate("""() => { const n = document.querySelectorAll('.sx-thanks'), a = n[0].querySelector('a'), r = n[0].getBoundingClientRect();
                const nav = n[0].closest('.sx-nav');
                return { count: n.length, text: n[0].textContent, href: a && a.href, rel: a && a.rel, right: r.right <= innerWidth,
                         seen: !nav || (r.bottom <= innerHeight + scrollY && nav.scrollHeight <= nav.clientHeight + 1) }; }""")
            profile = "github.com/" + href.split("/")[3]
            check(got["count"] == 1 and got["text"] == f"Like this feature? Support {name}: donation options on {profile}.",
                  label + " text", got)
            check(got["href"] == (None if view[0].startswith("ps5") else href) and got["rel"] in (None, "noopener noreferrer"), label + " link", got)
            check(got["right"] and (got["seen"] or view[0] == "phone"), label + " is seen", got)
            if shots and (size == "normal" or view[0] == "ps5-720"):
                page.screenshot(path=str(shots / f"thanks-{view[0]}-{size}-{section}.png"))
        check(not errors, view[0] + " no page errors", errors)
        browser.close()
        pw.stop()
print("failures:", failures)
sys.exit(bool(failures))
