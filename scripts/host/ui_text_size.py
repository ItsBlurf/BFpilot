"""Text size check: every section, tab and dialog at every size and screen.

Nothing may stick out of the page, no button may cut its label, sections fill
the screen without a page scrollbar, the file list keeps its place, and the
choice survives a reload. ps5-tv is the page size the console's browser reports.
Usage: python scripts/host/ui_text_size.py [OUT_DIR]   (against ui-env)
"""
import json
import sys
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ui_harness import PS5_UA, URL, overflow, run_axe, session  # noqa: E402

OUT = Path(sys.argv[1] if len(sys.argv) > 1 else "ui-text-out")
OUT.mkdir(parents=True, exist_ok=True)
SCREENS = [("ps5-tv", 1540, 700, PS5_UA), ("ps5-1080", 1920, 1080, PS5_UA), ("ps5-720", 1280, 720, PS5_UA),
           ("laptop", 1366, 768, None), ("desktop", 1920, 1080, None), ("phone", 390, 844, None)]
SIZES = {"normal": 1, "large": 1.2, "xlarge": 1.4}
failures = []

CUT = """() => [...document.querySelectorAll('button,summary,label,h2,h3,dt,dd,.status,.legend-item,.sx-badge')].filter(e => {
  if (!e.offsetParent || e.matches('.name')) return false;
  const s = getComputedStyle(e);
  return e.scrollWidth > e.clientWidth + 1 && s.display !== 'inline' && s.textOverflow !== 'ellipsis' ||
    e.matches('button') && e.scrollHeight > e.clientHeight + 2; })
  .map(e => (e.id || e.className || e.tagName) + ':' + e.innerText.slice(0, 30) + ` ${e.scrollWidth}/${e.clientWidth} ${e.scrollHeight}/${e.clientHeight}`).slice(0, 6)"""
# Controls that cover each other (siblings in one row or grid).
OVERLAP = """() => { const out = [], all = [...document.querySelectorAll('button,input,select,summary')].filter(e => e.offsetParent && !e.closest('.list,#job') && (e.matches('summary') || !e.closest('details:not([open])')));
  const box = new Map(all.map(e => [e, e.getBoundingClientRect()]));
  for (let i = 0; i < all.length; i++) for (let j = i + 1; j < all.length; j++) {
    const a = box.get(all[i]), b = box.get(all[j]);
    if (all[i].contains(all[j]) || all[j].contains(all[i]) || !a.width || !b.width) continue;
    if (all[i].closest('.sx-scroll') !== all[j].closest('.sx-scroll')) continue;
    if (Math.min(a.right, b.right) - Math.max(a.left, b.left) > 1.5 && Math.min(a.bottom, b.bottom) - Math.max(a.top, b.top) > 1.5)
      out.push((all[i].id || all[i].innerText) + ' x ' + (all[j].id || all[j].innerText)); }
  return out.slice(0, 5); }"""


def check(ok, label, detail=""):
    if not ok:
        failures.append(f"{label}: {detail}")
        print("FAIL", label, detail, flush=True)


def look(page, label, scrolls=True, dialog=None):
    page.wait_for_timeout(150)
    page.screenshot(path=str(OUT / (label.replace(" ", "-").replace("/", "-") + ".png")))
    o = overflow(page)
    check(not o, label + " fits the width", o)
    cut = page.evaluate(CUT)
    check(not cut, label + " labels not cut", cut)
    if not dialog:
        over = page.evaluate(OVERLAP)
        check(not over, label + " controls apart", over)
    if not scrolls:
        sh = page.evaluate("document.scrollingElement.scrollHeight - innerHeight")
        check(sh <= 2, label + " page does not scroll", sh)


def api(route, post=False):
    r = urllib.request.Request(URL.rstrip("/") + route, data=b"" if post else None, headers={"X-BFpilot-Action": "extras"})
    return json.loads(urllib.request.urlopen(r).read())


def open_section(page, name):
    page.click(f'#sections [data-section="{name}"]')
    page.wait_for_timeout(500)


for screen in SCREENS:
    name, width, height, ua = screen
    api("/api/settings/prefs?text_size=normal", post=True)
    pw, browser, page, errors = session(screen)
    page.on("dialog", lambda d: d.dismiss())
    wide = width > 760
    for size, factor in SIZES.items():
        tag = f"{name} {size}"
        page.goto(URL + ("?fullscreen=1" if name == "ps5-1080" else ""), wait_until="load")
        page.wait_for_selector("#list .file-row")
        open_section(page, "settings")
        page.wait_for_selector(".sx-chips button")
        page.click(f'.sx-chips button[data-key="{size}"]')
        page.wait_for_timeout(250)
        check(page.evaluate("document.activeElement.dataset.key") == size, tag + " keeps focus on the chosen size")
        got = page.evaluate("parseFloat(getComputedStyle(document.querySelector('.sx-chips button')).fontSize)")
        check(abs(got - (17 if ua else 15) * factor) < .1, tag + " text really scales", got)
        page.reload(wait_until="load")
        page.wait_for_selector("#list .file-row")
        page.wait_for_timeout(300)
        check(page.evaluate("document.documentElement.dataset.text") == size, tag + " survives a reload")
        # Most consoles show two drives in the header.
        page.evaluate("""() => { const b = document.querySelector('.storage-item-btn'); if (b && document.querySelectorAll('.storage-item-btn').length < 2) b.after(b.cloneNode(true)); }""")
        page.wait_for_timeout(100)
        tall = wide and name.startswith("ps5") and width / factor > 1240
        look(page, tag + " files", scrolls=not tall)
        row = page.evaluate("""() => { const r = [...document.querySelectorAll('.file-row')].map(e => e.getBoundingClientRect());
          return r.slice(1).map((b, i) => Math.abs(b.top - r[i].bottom)).reduce((a, b) => Math.max(a, b), 0); }""")
        check(row < .6, tag + " rows touch without overlap", row)
        seen = page.evaluate("""() => { const l = document.getElementById('list').getBoundingClientRect();
          const end = Math.min(document.querySelector('.browser').getBoundingClientRect().bottom, document.getElementById('controller-legend').getBoundingClientRect().top);
          return Math.floor((end - l.top) / document.querySelector('.file-row').offsetHeight) - 1; }""")
        least = 5 if height / factor > 560 else 4  # the tightest: extra large on the short TV page
        check(seen >= least or not wide, f"{tag} shows at least {least} files", seen)
        # The crowded toolbar: one selected file offers the most buttons.
        page.evaluate("document.querySelector('.file-row:not(.parent) .chk-col').click()")
        look(page, tag + " files selected")
        page.evaluate("document.querySelector('.action-menu').open = true")
        look(page, tag + " files menu", dialog=True)
        page.evaluate("document.querySelector('.action-menu').open = false")
        for button, box in (("job-results", "results-overlay"), ("network-connections", "smb-overlay"), ("view-logs", "log-overlay")):
            page.evaluate(f"document.getElementById('{button}').click()")
            page.wait_for_timeout(350)
            look(page, f"{tag} {box}", dialog=True)
            page.keyboard.press("Escape")
            page.evaluate("""b => { const n = document.getElementById(b); if (!n.hidden && n.style.display !== 'none') {
              const c = n.querySelector('[id$=close]'); if (c) c.click(); } }""", box)
            page.wait_for_timeout(150)
        for sec in ("packages", "payloads", "storage", "settings"):
            open_section(page, sec)
            page.wait_for_selector(".sx-page")
            look(page, f"{tag} {sec}", scrolls=not wide)
            tabs = page.eval_on_selector_all(".sx-tabs button", "b => b.map(x => x.dataset.view)")
            for tab in tabs[1:]:
                page.click(f'.sx-tabs button[data-view="{tab}"]')
                page.wait_for_timeout(450)
                look(page, f"{tag} {sec}/{tab}", scrolls=not wide)
        if size != "large":
            v = run_axe(page)
            check(not v, tag + " settings axe", v)
    # The list keeps its place when the size changes while it is hidden.
    page.evaluate("""() => { state.entries = Array.from({length: 400}, (_, i) => ({name: 'f' + i, size: 1, mtime: 1, mode: 420})); drawList();
      document.getElementById('list').scrollTop = 100 * fileRowHeight(); }""") if page.evaluate("currentSection === 'files'") else None
    open_section(page, "files")
    page.evaluate("""() => { state.entries = Array.from({length: 400}, (_, i) => ({name: 'f' + i, size: 1, mtime: 1, mode: 420})); drawList();
      document.getElementById('list').scrollTop = 100 * fileRowHeight(); }""")
    open_section(page, "settings")
    page.wait_for_selector(".sx-chips button")
    page.click('.sx-chips button[data-key="normal"]')
    open_section(page, "files")
    at = page.evaluate("document.getElementById('list').scrollTop / fileRowHeight()")
    drawn = page.evaluate("document.querySelectorAll('.virtual-scroller .file-row').length && [...document.querySelectorAll('.virtual-scroller .file-row')].some(r => Math.abs(r.getBoundingClientRect().top - document.getElementById('list').getBoundingClientRect().top) < 80)")
    check(abs(at - 100) < 1 and drawn, name + " list keeps its place", (at, drawn))
    check(not errors, name + " no page errors", errors)
    if ua:  # a console browser that lost its storage gets the saved size back
        api("/api/settings/prefs?text_size=xlarge", post=True)
        page.evaluate("localStorage.clear()")
        page.reload(wait_until="load")
        page.wait_for_function("document.documentElement.dataset.text === 'xlarge'", timeout=5000)
        api("/api/settings/prefs?text_size=normal", post=True)
    browser.close()
    pw.stop()
print("FAILURES:", len(failures))
sys.exit(1 if failures else 0)
