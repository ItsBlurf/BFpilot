"""Offline check of Files sidebars, transfers and dates for every language and size.

Use the same Playwright environment as ui_language.py. Optionally pass a folder
for sample screenshots and failures. All requests are intercepted in Chrome.
"""
import sys
from urllib.parse import urlsplit

from ui_harness import Path, VIEWPORTS, session

ASSETS = Path(__file__).resolve().parents[2] / 'assets'
URL = 'http://127.0.0.1:18746/'
LABEL = 'FamilienarchivWeihnachtsferienUndSommerurlaubsaufnahmen2026'
FOLDER = '/mnt/usb0/Backups/' + LABEL + '/الصور العائلية'
FILE = 'Urlaubsfotos_2026_العائلة.jpg'
MODIFIED = 1797251400
OUT = Path(sys.argv[1]) if len(sys.argv) > 1 else None
LANGUAGES = ('en', 'de', 'fr', 'it', 'ar', 'fa')
SIZES = ('normal', 'large', 'xlarge')

# Distinguish intentional ellipses on user names from clipped controls.
# Even overflow-x:hidden can mask a too-wide grid from a viewport-only check.
MEASURE = r"""({lang, size, label, folder, filename, modified}) => {
  const failures = [];
  const one = selector => document.querySelector(selector);
  const root = document.documentElement;
  if (root.lang !== lang || root.dataset.text !== size ||
      getComputedStyle(root).direction !== (lang === 'ar' || lang === 'fa' ? 'rtl' : 'ltr')) failures.push('wrong locale or size');
  const locale = lang === 'ar' || lang === 'fa' ? 'en' : lang;
  const date = new Date(modified * 1000);
  if (BF.dateLocale() !== locale || formatDate(modified) !== date.toLocaleString(locale) ||
      one('.file-row:not(.parent) .mtime').textContent !== date.toLocaleDateString(locale)) {
    failures.push('date does not match ' + locale);
  }
  if (!one('#list').textContent.includes(filename) ||
      one('#places button[data-path="' + folder + '"] .place-label').textContent !== label ||
      one('.target-label').textContent !== label || one('.target-meta').textContent !== folder ||
      one('#target-path').value !== folder) failures.push('name or path was changed');
  if (one('#network-connections').textContent !== BF.formatText('Network Connections')) {
    failures.push('network connections label not exercised');
  }
  // A path can have the correct textContent while displaying as data/.
  // Check the actual glyph order of the leading slash and first letter.
  if (lang === 'ar' || lang === 'fa') {
    for (const selector of ['#target-grid button', '.target-meta', '.detail-row span:last-child', '.place-meta']) {
      const el = [...document.querySelectorAll(selector)].find(n => /^\/[a-z]/.test(n.textContent));
      if (!el) { failures.push(selector + ' missing path'); continue; }
      const node = document.createTreeWalker(el, NodeFilter.SHOW_TEXT).nextNode();
      const offset = node.data.indexOf('/');
      const left = i => {
        const r = document.createRange();
        r.setStart(node, offset + i);
        r.setEnd(node, offset + i + 1);
        return r.getBoundingClientRect().left;
      };
      if (offset < 0 || left(0) >= left(1)) failures.push(selector + ' reversed path');
    }
  }
  for (const id of ['copy-target','move-target','target-current','open-target','copy','move','paste','clear-clipboard']) {
    const b = document.getElementById(id);
    if (!b || !b.offsetWidth || !b.innerText.trim()) failures.push(id + ' missing');
  }
  for (const side of document.querySelectorAll('.rail,.target')) {
    const box = side.getBoundingClientRect();
    if (box.left < -1 || box.right > root.clientWidth + 1) failures.push(side.className + ' outside page');
    if (side.scrollWidth > side.clientWidth + 1) failures.push(side.className + ' scrolls sideways');
    for (const el of side.querySelectorAll('button,input,.rail-title,.rail-tools,.transfer-section,.target-grid,.target-actions,.target-buttons')) {
      const r = el.getBoundingClientRect();
      if (!r.width) continue;
      const name = el.id || el.className || el.tagName;
      if (r.left < box.left - 1 || r.right > box.right + 1) failures.push(name + ' outside ' + side.className);
      if (el.matches('input')) continue; // long user paths scroll inside the field
      if (el.scrollWidth > el.clientWidth + 1) failures.push(name + ' too wide');
      if (el.matches('button') && el.scrollHeight > el.clientHeight + 2) failures.push(name + ' too tall');
    }
  }
  return failures;
}"""


def run(view):
    name = view[0]
    pw, browser, page, errors = session(view, False)
    page.set_default_timeout(3500)
    fixtures = {
        '/api/fs/list': dict(entries=[dict(name=FILE, size=2389128, mode=420, mtime=MODIFIED)]),
        '/api/fs/places': dict(networkProtocols=['smb', 'ftp', 'webdav'], places=[
            dict(kind='root', label='Root', path='/'),
            dict(kind='internal', label='Data', path='/data'),
            dict(kind='usb', label='USB Drive 1', path='/mnt/usb0'),
            dict(kind='shortcut', label=LABEL, path=FOLDER, custom=True),
        ]),
    }

    def intercept(route):
        path = urlsplit(route.request.url).path
        if path in ('/', '/languages.js', '/sections.js', '/icon.png'):
            return route.fulfill(path=ASSETS / (path[1:] or 'files.html'))
        if path == '/features.js':
            return route.fulfill(content_type='application/javascript', body="window.BFOff = []; window.BFCopy = 'both';")
        return route.fulfill(json=fixtures.get(path, {}))

    page.route('**/*', intercept)
    page.emulate_media(reduced_motion='reduce')
    try:
        for size in SIZES:
            fixtures['/api/settings/prefs'] = dict(text_size=size, copy_mode='both')
            for lang in LANGUAGES:
                tag = f'{name}-{size}-{lang}'
                if page.url == 'about:blank':
                    page.goto(URL)
                page.evaluate("""([lang, size]) => {
                  localStorage.setItem('bfpilot:lang:v1',lang);
                  localStorage.setItem('bfpilot:text-size:v1',size);
                }""", [lang, size])
                page.reload()
                page.wait_for_selector('.file-row:not(.parent) .name')
                if not page.is_visible('.place-meta'):
                    page.click('#rail-toggle')
                    page.wait_for_selector('.place-meta')
                page.locator('.target-label').click()
                page.evaluate('document.fonts.ready')
                failed = page.evaluate(MEASURE, dict(lang=lang, size=size, label=LABEL, folder=FOLDER,
                                                     filename=FILE, modified=MODIFIED))
                if OUT and (failed or (lang in ('de', 'ar') and size == 'xlarge')):
                    page.screenshot(path=OUT / (tag + '.png'), full_page=True)
                if failed:
                    print(tag, failed, flush=True)
                    errors.append(tag)
        return errors
    finally:
        browser.close()
        pw.stop()


if __name__ == '__main__':
    if OUT:
        OUT.mkdir(parents=True, exist_ok=True)
    failures = []
    for viewport in VIEWPORTS:
        failures.extend(run(viewport))
    if failures:
        print('Failed:', failures)
        sys.exit(1)
    print(f'Files sidebar and transfer layout passed at 5 viewports × 3 sizes × {len(LANGUAGES)} languages')
