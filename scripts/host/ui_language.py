"""Check translated Files/Settings and the network dialog on fixture data.
Playwright intercepts all URLs, including the page. No server or PS5 is used.
"""
import sys
from urllib.parse import urlsplit
from ui_harness import Path, VIEWPORTS, overflow, run_axe, session

assets = Path(__file__).resolve().parents[2] / 'assets'
labels = {'en': 'Settings', 'de': 'Einstellungen', 'fr': 'Réglages', 'it': 'Impostazioni'}
url = 'http://127.0.0.1:18746/'
out = Path(sys.argv[1]) if len(sys.argv) > 1 else None
if out:
    out.mkdir(parents=True, exist_ok=True)


def check(viewport):
    name, w, height, _ = viewport
    pw, browser, page, errors = session(viewport)
    page.set_default_timeout(3000)
    requests = []
    fixtures = {
        '/api/settings/prefs': dict(text_size='xlarge', copy_mode='both', packages=True,
                                    payloads=True, storage=True, fan=True),
        '/api/settings/system': dict(fan=dict(on=True, supported=True, target=81, min=50, stock=91),
                                     temps=dict(cpu=50, gpu=49)),
        '/api/fs/list': dict(entries=[dict(name='Settings', size=3, mode=420, mtime=1)]),
        '/api/fs/places': dict(places=[dict(path='/data', kind='internal', label='Data')]),
    }

    def intercept(route):
        path = urlsplit(route.request.url).path
        requests.append(path)
        if path in ('/', '/languages.js', '/sections.js', '/icon.png'):
            return route.fulfill(path=assets / (path[1:] or 'files.html'))
        if path == '/features.js':
            return route.fulfill(content_type='application/javascript', body='')
        return route.fulfill(json=fixtures.get(path, {}))

    page.route('**/*', intercept)
    try:
        page.goto(url)
        page.wait_for_selector('#list .name')
        page.click('[data-section=settings]')
        page.wait_for_selector('#sx-language')
        assert '/languages.js' not in requests
        for lang in ('de', 'fr', 'it', 'en', 'de'):
            button = '#sx-language [data-key=' + lang + ']'
            page.click(button)
            page.wait_for_selector(button + '[aria-pressed=true]')
            page.wait_for_function('lang => document.documentElement.lang === lang', arg=lang)
            assert page.inner_text('[data-section=settings]') == labels[lang]
            assert page.evaluate('localStorage.getItem("bfpilot:lang:v1")') == lang
            assert page.evaluate('document.activeElement.dataset.key') == lang
            assert page.evaluate('''[...document.querySelectorAll(".sx-opt.choice > .sx-main")]
                .every(el => el.clientWidth > 100)''')
            assert not overflow(page), (name, lang, overflow(page))
        assert requests.count('/languages.js') == 1
        assert not run_axe(page), run_axe(page)
        if out:
            page.screenshot(path=out / (name + '-settings.png'))
        page.click('[data-section=files]')
        assert 'Settings' in page.inner_text('#list')
        page.reload()
        page.wait_for_selector('#list .name')
        assert page.inner_text('[data-section=settings]') == labels['de']
        assert 'Settings' in page.inner_text('#list')
        if out:
            page.screenshot(path=out / (name + '-files.png'))
        page.click('#network-connections')
        page.wait_for_selector('#smb-record')
        page.focus('#smb-unsigned')
        for control in ('#smb-title', '#smb-unsigned', '#smb-close', '#smb-save', '#network-test', '#smb-remove'):
            box = page.locator(control).bounding_box()
            assert 0 <= box['y'] and box['y'] + box['height'] <= height, (name, control, box)
            assert 0 <= box['x'] and box['x'] + box['width'] <= w, (name, control, box)
        assert not run_axe(page), run_axe(page)
        if out:
            page.screenshot(path=out / (name + '-smb.png'))
        page.keyboard.press('Escape')
        assert page.is_hidden('#smb-overlay')
        assert not errors, errors
        print(name, 'passed')
    except Exception:
        if out:
            page.screenshot(path=out / (name + '-error.png'))
        print(name, errors, page.inner_text('body')[:350])
        raise
    finally:
        browser.close()
        pw.stop()


for v in VIEWPORTS:
    check(v)
