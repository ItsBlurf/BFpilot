"""Payload pictures: library cards keep the icon of where a payload came from,
and each GitHub repository button shows its project's picture (catalog icon,
then an icon file in the repository, then the owner's profile picture).

Usage: python scripts/host/ui_payload_icons.py [SCREENSHOT_FOLDER]   (against ui-env)
"""
import json
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ui_harness import URL, VIEWPORTS, session  # noqa: E402

failures = 0
shots = Path(sys.argv[1]) if len(sys.argv) > 1 else None
REPOS = ["fixture/payloads", "fixture/withicon", "fixture/big", "nobody/x"]


def check(ok, label, detail: object = ""):
    global failures
    if not ok:
        failures += 1
        print("FAIL", label, detail, flush=True)


def call(route, data=None, **args):
    url = URL + route + ("?" + urllib.parse.urlencode(args) if args else "")
    req = urllib.request.Request(url, data=data, headers={"X-BFpilot-Action": "extras"})
    try:
        return json.loads(urllib.request.urlopen(req, timeout=90).read() or b"{}")
    except urllib.error.HTTPError as e:
        return json.loads(e.read() or b"{}")


def wait_job():
    for _ in range(300):
        j = call("api/payloads/job")
        if j.get("state") != "running":
            return j
        time.sleep(0.1)
    return {}


for repo in REPOS:
    call("api/payloads/github/repos/add", b"", repo=repo)
call("api/payloads/catalog", source=0)  # the catalog view loads it the same way
call("api/payloads/catalog/download", b"", source=0, id="hello", mode="replace")
check(wait_job().get("state") == "done", "catalog download")
call("api/payloads/github/download", b"", repo="fixture/withicon", tag="v1", asset="x.elf")  # no such release: refused
call("api/settings/prefs", b"", text_size="normal")

PICS = """() => [...document.querySelectorAll('.sx-chips button')].filter(b => b.dataset.key && b.dataset.key.includes('/')).map(b => {
  const i = b.querySelector('img.sx-chip-pic'), s = b.querySelector('span.sx-chip-pic');
  // A picture still waiting its turn has no src yet (and counts as complete).
  return {repo: b.dataset.key, img: !!i, w: i ? i.naturalWidth : 0, done: i ? !!i.getAttribute('src') && i.complete : true,
          letter: s ? s.textContent : '',
          inside: (() => { const r = b.getBoundingClientRect(), p = (i || s || b).getBoundingClientRect();
                           return p.left >= r.left - 1 && p.right <= r.right + 1 && p.top >= r.top - 1 && p.bottom <= r.bottom + 1; })()};
})"""

for view in VIEWPORTS:
    if view[0] not in ("ps5-tv", "desktop", "phone"):
        continue
    tag = view[0]
    pw, browser, page, errors = session(view, False)
    live, most = [0], [0]

    def started(r):
        if "/api/payloads/github/icon" in r.url:
            live[0] += 1
            most[0] = max(most[0], live[0])

    def ended(r):
        if "/api/payloads/github/icon" in r.url:
            live[0] -= 1

    page.on("request", started)
    page.on("requestfinished", ended)
    page.on("requestfailed", ended)
    page.goto(URL)
    page.wait_for_selector(".file-row")
    page.click('#sections [data-section="payloads"]')
    page.wait_for_selector('.sx-nav [data-view="github"]')
    page.click('.sx-nav [data-view="github"]')
    page.wait_for_selector('.sx-chips button[data-key="nobody/x"]')
    for _ in range(300):
        pics = page.evaluate(PICS)
        if pics and all(p["done"] for p in pics):
            break
        page.wait_for_timeout(100)
    check(all(p["done"] for p in page.evaluate(PICS)), tag + " every picture loaded or replaced")
    by = {p["repo"]: p for p in page.evaluate(PICS)}
    check(by["fixture/payloads"]["img"] and by["fixture/payloads"]["w"] == 16, tag + " catalog icon of the project", by["fixture/payloads"])
    check(by["fixture/withicon"]["img"] and by["fixture/withicon"]["w"] == 16, tag + " icon file of the repository", by["fixture/withicon"])
    check(by["fixture/big"]["img"] and by["fixture/big"]["w"] == 1, tag + " owner's profile picture", by["fixture/big"])
    check(not by["nobody/x"]["img"] and by["nobody/x"]["letter"] == "N", tag + " no picture: the first letter", by["nobody/x"])
    check(all(p["inside"] for p in by.values()), tag + " pictures stay inside their buttons", by)
    check(most[0] <= 1, tag + " pictures load one after another", most[0])
    if shots:
        page.screenshot(path=str(shots / f"{tag}-github.png"))
    page.click('.sx-nav [data-view="library"]')
    page.wait_for_selector('.sx-card:has-text("hello.elf")')
    page.wait_for_timeout(500)
    card = page.evaluate("""() => { const c = [...document.querySelectorAll('.sx-card')].find(x => x.textContent.includes('hello.elf'));
      const i = c && c.querySelector('img'); return {img: !!i, w: i ? i.naturalWidth : 0}; }""")
    check(card["img"] and card["w"] == 16, tag + " library card shows the catalog icon", card)
    if shots:
        page.screenshot(path=str(shots / f"{tag}-library.png"))
    check(not errors, tag + " no page errors", errors)
    browser.close()
    pw.stop()
for repo in REPOS:
    call("api/payloads/github/repos/remove", b"", repo=repo)
print(f"{failures} failures")
sys.exit(1 if failures else 0)
