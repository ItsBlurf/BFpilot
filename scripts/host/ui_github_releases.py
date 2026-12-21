"""GitHub releases with many files (zftpd ships PS4 and PS5 builds of each):
the release name keeps its width, the newest release shows its PS5 files,
PS4 files and older releases open on request with the controller kept there,
and a download that fails at once still says so in a large message.

Usage: python scripts/host/ui_github_releases.py [SCREENSHOT_FOLDER]   (against ui-env)
"""
import json
import os
import ssl
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ui_harness import URL, VIEWPORTS, session  # noqa: E402

failures = 0
shots = Path(sys.argv[1]) if len(sys.argv) > 1 else None
REPO = "fixture/manyfiles"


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


# The fixture's own test CA (ui-env writes it to /tmp/bfui/tls in WSL).
FIXTURE_CA = os.environ.get("BFPILOT_FIXTURE_CA", "//wsl.localhost/PoorDS4-analysis/tmp/bfui/tls/ca.pem")


def fixture_mode(**mode):
    # Verified against the fixture's CA; the address has no hostname.
    ctx = ssl.create_default_context(cafile=FIXTURE_CA)
    ctx.check_hostname = False
    port = int(os.environ.get("BFPILOT_FIXTURE_PORT", "18443"))
    urllib.request.urlopen(f"https://127.0.0.1:{port}/_mode?" + urllib.parse.urlencode(mode), context=ctx, timeout=10).read()


CARDS = """() => [...document.querySelectorAll('.sx-rows > .sx-row[data-tag]')].map(c => {
  const r = c.getBoundingClientRect(), n = c.querySelector('.sx-name').getBoundingClientRect();
  const files = [...c.querySelectorAll('.sx-acts button')].map(b => b.textContent);
  const out = [...c.querySelectorAll('.sx-acts button')].filter(b => b.getBoundingClientRect().right > r.right + 1).length;
  return { tag: c.dataset.tag, rel: c.classList.contains('sx-rel'), nameW: n.width, cardW: r.width, files, out }; })"""

call("api/payloads/github/repos/add", b"", repo=REPO)
for view in [v for v in VIEWPORTS if v[0] in ("ps5-tv", "ps5-720", "phone")]:
    tag = view[0]
    pw, browser, page, errors = session(view, True)
    page.goto(URL)
    page.wait_for_selector(".file-row")
    page.click('#sections [data-section="payloads"]')
    page.wait_for_selector('.sx-nav [data-view="github"]')
    page.click('.sx-nav [data-view="github"]')
    page.wait_for_selector(f'.sx-chips button[data-key="{REPO}"]')
    page.click(f'.sx-chips button[data-key="{REPO}"]')
    page.wait_for_function("document.querySelectorAll('.sx-rows > .sx-row[data-tag]').length === 3")
    cards = page.evaluate(CARDS)
    first, second = cards[0], cards[1]
    check(first["rel"] and first["nameW"] > first["cardW"] * 0.5, tag + " the release name keeps its width", first)
    check([f.split(" (")[0] for f in first["files"]] == ["zftpd-ps5-v1.7.1.bin", "zftpd-ps5-v1.7.1.elf", "zftpd-ps5-zhttp-v1.7.1.bin",
          "zftpd-ps5-zhttp-v1.7.1.elf", "Show PS4 files"], tag + " newest release: PS5 files, PS4 files behind one button", first["files"])
    check(not second["rel"] and second["files"] == ["Show files (8)"], tag + " older releases are folded", second)
    check(not any(c["out"] for c in cards), tag + " no file button outside its release", cards)
    if shots:
        page.screenshot(path=str(shots / f"{tag}-releases.png"))
    page.click('.sx-row[data-tag="v1.7.1"] button:has-text("Show PS4 files")')
    page.wait_for_timeout(200)
    first = page.evaluate(CARDS)[0]
    check(len(first["files"]) == 8 and first["files"][4].startswith("zftpd-ps4-"), tag + " PS4 files open after the PS5 ones", first["files"])
    check(page.evaluate("document.activeElement.closest('.sx-row')?.dataset.tag") == "v1.7.1", tag + " focus stays on that release")
    page.click('.sx-row[data-tag="v1.7.0"] button:has-text("Show files")')
    page.wait_for_timeout(200)
    second = page.evaluate(CARDS)[1]
    check(second["rel"] and len(second["files"]) == 5, tag + " an older release opens like the newest", second["files"])
    check(page.evaluate("document.activeElement.closest('.sx-row')?.dataset.tag") == "v1.7.0", tag + " focus moves into the opened release")
    # A download that fails at once (here a redirect to a host BFpilot refuses) still shows its result.
    fixture_mode(evilredirect=1)
    page.click('.sx-row[data-tag="v1.7.1"] button:has-text("zftpd-ps5-v1.7.1.elf")')
    try:
        page.wait_for_selector(".toast.show.err", timeout=8000)
        toast = page.evaluate("(() => { const t = document.querySelector('.toast'); return { text: t.textContent, px: parseFloat(getComputedStyle(t).fontSize) }; })()")
    except Exception:
        toast = None
    fixture_mode()
    check(toast and toast["text"] and "started" not in toast["text"], tag + " a failed download says so", toast)
    check(toast and toast["px"] >= 18, tag + " messages are large", toast)
    if shots and toast:
        page.screenshot(path=str(shots / f"{tag}-failed.png"))
    thanks = page.inner_text(".sx-nav .sx-thanks")
    check("ItsPLK" in thanks and "github.com/itsPLK" in thanks, tag + " thanks names ItsPLK and the profile", thanks)
    check(not errors, tag + " no page errors", errors)
    browser.close()
    pw.stop()
call("api/payloads/github/repos/remove", b"", repo=REPO)
lib = call("api/payloads/library").get("payloads", [])
check(not any(p["name"].startswith("zftpd") for p in lib), "nothing was added to the library", [p["name"] for p in lib])
print(f"{failures} failures")
sys.exit(1 if failures else 0)
