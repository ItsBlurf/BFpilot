"""Fullscreen in the page: the button, the setting, and the reopened page.

The console side is answered here (test_fullscreen.py covers it), so this
checks what the page asks for and how it looks.
Usage: python scripts/host/ui_fullscreen.py [OUT_DIR]   (against ui-env)
"""
import json
import sys
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ui_harness import PS5_UA, URL, overflow, run_axe, session  # noqa: E402

OUT = Path(sys.argv[1] if len(sys.argv) > 1 else "ui-full-out")
OUT.mkdir(parents=True, exist_ok=True)
TV, FULL, PC = ("tv", 1540, 700, PS5_UA), ("full", 1920, 1080, PS5_UA), ("pc", 1920, 1080, None)
failures = []


def check(ok, label, detail=""):
    print("ok  " if ok else "FAIL", label, "" if ok else detail, flush=True)
    if not ok:
        failures.append(label)


def prefs(**change):
    r = urllib.request.Request(URL.rstrip("/") + "/api/settings/prefs?" + urllib.parse.urlencode(change), data=b"",
                               headers={"X-BFpilot-Action": "extras"})
    json.loads(urllib.request.urlopen(r).read())


class Tv:
    """A page whose fullscreen requests are answered and written down."""

    def __init__(self, screen, where="", answer=(200, {"ok": True}), wait=True):
        self.asked, self.ready, self.answer = [], 0, answer
        self.pw, self.browser, self.page, self.errors = session(screen)
        self.page.on("dialog", lambda d: d.dismiss())
        self.page.route("**/api/settings/fullscreen**", self.reply)
        self.open(where)

    def reply(self, route):
        parts = urllib.parse.urlsplit(route.request.url)
        if route.request.headers.get("x-bfpilot-action") != "extras" or route.request.method != "POST":
            failures.append("fullscreen request without the action header")
        if parts.path.endswith("/ready"):
            self.ready += 1
            return route.fulfill(json={"ok": True})
        self.asked.append(dict(urllib.parse.parse_qsl(parts.query)))
        return route.fulfill(status=self.answer[0], json=self.answer[1])

    def open(self, where):
        self.page.goto(URL.rstrip("/") + "/" + where, wait_until="load")
        self.page.wait_for_selector(".file-row", state="attached")
        self.page.wait_for_timeout(600)

    def label(self):
        return self.page.get_attribute("#fullscreen", "aria-label")

    def close(self):
        check(not self.errors, "no page errors", self.errors)
        self.browser.close()
        self.pw.stop()


GAPS = """() => {
  const r = (s) => document.querySelector(s).getBoundingClientRect(), top = r('header.top'), legend = r('#controller-legend');
  const body = r(legend.height ? '.browser' : '.sx-page'), end = legend.height ? legend.top : innerHeight;
  return {left: top.left, top: top.top, right: innerWidth - top.right, under: end - body.bottom,
          scrolls: document.scrollingElement.scrollHeight - innerHeight};
}"""


def fills(t, label):
    """No empty strip around the bar or under the content."""
    for name in ("packages", "payloads", "storage", "settings", "files"):
        t.page.click(f'#sections [data-section="{name}"]')
        t.page.wait_for_timeout(700)
        t.page.screenshot(path=str(OUT / f"{label}-{name}.png"))
        g = t.page.evaluate(GAPS)
        check(not (g["left"] or g["top"] or g["right"]) and 0 <= g["under"] <= 18 and g["scrolls"] <= 0,
              f"{label}: {name} fills the window", g)


prefs(fullscreen=0, text_size="normal")

# The button in the normal browser window.
t = Tv(TV, "#" + urllib.parse.quote("/data/pkg", safe=""))
check(t.page.is_visible("#fullscreen") and t.label() == "Fullscreen" and not t.ready, "the button is there")
a, b = t.page.locator("#fullscreen").bounding_box(), t.page.locator("#terminate-top").bounding_box()
check(0 < b["x"] - a["x"] - a["width"] < 30 and abs(a["y"] - b["y"]) < 2 and abs(a["height"] - b["height"]) < 2,
      "it sits next to Exit", (a, b))
t.page.click("#fullscreen")
t.page.wait_for_timeout(300)
check(t.asked == [{"on": "1", "view": "files", "path": "/data/pkg"}], "it asks for this folder", t.asked)
t.page.click('#sections [data-section="storage"]')
t.page.click("#fullscreen")
t.page.wait_for_timeout(300)
check(t.asked[-1]["view"] == "storage", "it asks for this section", t.asked)
fills(t, "window")
t.answer = (501, {"ok": False, "error": "Fullscreen unavailable. Keep using this window or try again later."})
t.page.click("#fullscreen")
t.page.wait_for_timeout(300)
check("Keep using this window" in t.page.inner_text("body") and t.page.is_enabled("#fullscreen"), "a refusal is shown and the page goes on")
t.close()

# The page the PS5 opened over the whole screen.
t = Tv(FULL, "?fullscreen=1&view=settings#" + urllib.parse.quote("/data/pkg", safe=""))
t.page.wait_for_selector("#sx-full")
check(t.ready == 1 and not t.asked, "it says that it runs, once", (t.ready, t.asked))
check(t.page.get_attribute('[data-section="settings"]', "aria-selected") == "true" and t.label() == "Exit fullscreen", "the same section is open")
t.page.screenshot(path=str(OUT / "full-settings.png"))
t.page.click("#fullscreen")
t.page.wait_for_timeout(300)
check(t.asked == [{"on": "0", "view": "settings", "path": "/data/pkg"}], "the button goes back to the window", t.asked)
t.page.check("#sx-full")
t.page.wait_for_timeout(300)
fills(t, "screen")
for name in ("files", "packages", "payloads", "storage"):
    t.page.click(f'#sections [data-section="{name}"]')
    t.page.wait_for_timeout(700)
    t.page.screenshot(path=str(OUT / f"full-{name}.png"))
    check(not overflow(t.page), f"{name} fits", overflow(t.page))
check(t.page.evaluate("location.search") == "?fullscreen=1&view=settings", "folders keep the mode in the address")
check(not run_axe(t.page), "accessibility", run_axe(t.page))
t.close()

# "Open BFpilot in fullscreen": from the home screen only, and only once.
t = Tv(TV)
check(len(t.asked) == 1 and t.asked[0]["on"] == "1", "the setting opens fullscreen by itself", t.asked)
check(t.page.evaluate("location.search") == "?fullscreen=0", "the old page is marked")
t.page.reload(wait_until="load")
t.page.wait_for_timeout(800)
check(len(t.asked) == 1, "reloading does not open it again", t.asked)
t.open("?fullscreen=0")
check(len(t.asked) == 1, "the normal window stays a window", t.asked)
t.close()

# Other devices have no such button, whatever the setting.
t = Tv(PC)
check(not t.page.is_visible("#fullscreen") and not t.asked and not t.ready, "no button on a PC")
t.page.click('#sections [data-section="settings"]')
t.page.wait_for_selector("#sx-full")
check(t.page.is_checked("#sx-full"), "the setting is kept")
t.close()
prefs(fullscreen=0)

for size in ("large", "xlarge"):
    prefs(text_size=size)
    for screen, where in ((TV, ""), (FULL, "?fullscreen=1")):
        t = Tv(screen, where)
        t.page.screenshot(path=str(OUT / f"{screen[0]}-{size}.png"))
        check(not overflow(t.page), f"{screen[0]} {size} fits", overflow(t.page))
        t.close()
prefs(text_size="normal")
print(f"{len(failures)} failures")
sys.exit(1 if failures else 0)
