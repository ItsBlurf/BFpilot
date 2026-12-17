"""All locales and optional sections against an isolated PC fixture only."""
import sys
from pathlib import Path
from ui_harness import URL, VIEWPORTS, run_axe, session

if not URL.startswith("http://127.0.0.1:"):
    sys.exit("Requires the local all-features test fixture")
out = Path(sys.argv[1]) if len(sys.argv) > 1 else None
if out:
    out.mkdir(parents=True, exist_ok=True)

CHECK = """() => {
  const root = document.documentElement;
  const errors = [];
  if (root.scrollWidth > innerWidth + 1) errors.push('page width');
  for (const node of document.querySelectorAll('#sections button, .sx-page button, .sx-page .sx-scroll, .sx-panel')) {
    if (!node.offsetWidth) continue;
    if (node.scrollWidth > node.clientWidth + 2 ||
        (node.tagName === 'BUTTON' && node.scrollHeight > node.clientHeight + 2))
      errors.push([node.id || node.className, node.textContent.slice(0,45), node.scrollWidth-node.clientWidth]);
  }
  return errors.slice(0,4);
}"""
errors = []
total = 0
for view in VIEWPORTS:
    name = view[0]
    pw, browser, page, js_errors = session(view, False)
    page.set_default_timeout(6000)
    page.on("dialog", lambda dialog: dialog.dismiss())
    try:
        # Use the working tree for the three web assets and real API responses from the test server.
        assets = Path(__file__).resolve().parents[2] / "assets"
        for file in ("", "languages.js", "sections.js"):
            page.route(URL + file, lambda r: r.fulfill(path=assets / (r.request.url[len(URL):] or "files.html")))
        page.goto(URL)
        page.wait_for_selector('.file-row')
        for lang in ("en", "de", "fr", "it", "ar"):
            page.click('#sections [data-section=settings]')
            page.click('#sx-language [data-key=' + lang + ']')
            page.wait_for_selector('html[lang=' + lang + '] #sx-language [aria-pressed=true][data-key=' + lang + ']')
            for size in ("normal", "large", "xlarge"):
                page.click('.sx-set .sx-chips [data-key=' + size + ']')
                page.wait_for_function("s=>document.documentElement.dataset.text === s", arg=size)
                for section in ("packages", "payloads", "storage", "settings"):
                    page.click('#sections [data-section=' + section + ']')
                    page.wait_for_selector('#sx-language' if section == 'settings' else '.sx-nav')
                    page.wait_for_timeout(180)
                    key = f"{name}-{lang}-{size}-{section}"
                    problems = page.evaluate(CHECK)
                    if size == "normal" and name == "ps5-tv":
                        problems += run_axe(page)
                    if out and (problems or (name == "ps5-tv" and size == "normal")):
                        page.screenshot(path=out / (key + ".png"))
                    if problems:
                        errors.append(key)
                        print("FAIL", key, problems, flush=True)
                    total += 1
            print("Checked", name, lang, flush=True)
        if js_errors:
            errors.extend(js_errors)
            print("FAIL", name, js_errors)
    finally:
        browser.close()
        pw.stop()
print(total, "combinations,", len(errors), "failures")
sys.exit(bool(errors))
