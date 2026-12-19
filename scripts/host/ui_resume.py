"""Browser-only checks with a simulated mounted USB drive and copy endpoint."""
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

from ui_harness import session, VIEWPORTS, run_axe

assets = Path(__file__).resolve().parents[2] / 'assets'
for view in (VIEWPORTS[0], VIEWPORTS[-1]):
    pw, browser, page, errors = session(view, False)
    page.set_default_timeout(6000)
    requests = []

    def answer(route):
        path = urlsplit(route.request.url).path
        if path in ('/', '/sections.js', '/languages.js', '/icon.png'):
            return route.fulfill(path=assets / (path[1:] or 'files.html'))
        if path == '/features.js':
            return route.fulfill(content_type='application/javascript', body='')
        data = {}
        if path == '/api/fs/list':
            data['entries'] = [dict(name=n, dir=True, size=0, mode=511) for n in
                               ('System Volume Information', '$RECYCLE.BIN', 'Music')]
            data['entries'].append(dict(name='big.bin', dir=False, size=70 << 20, mode=420))
        elif path == '/api/settings/prefs':
            data.update(text_size='normal', copy_mode='paste')
        elif path == '/api/settings/system':
            data.update(fan=dict(on=False, supported=False), temps={})
        elif path == '/api/fs/copy':
            requests.append(parse_qs(route.request.post_data))
            return route.fulfill(status=409, json=dict(ok=False, error='fixture stopped'))
        return route.fulfill(json=data)

    try:
        page.route('**/*', answer)
        page.goto('http://127.0.0.1:18788/#/mnt/usb0')
        page.wait_for_selector('#list .name')
        page.click('[data-section=settings]')
        page.wait_for_selector('#sx-resume')
        assert not page.is_checked('#sx-resume')
        page.click('#sx-resume')
        assert page.evaluate('localStorage.getItem("bfpilot:resume:v1")') == '1'
        assert not run_axe(page)
        page.click('[data-section=files]')
        page.click('#more-menu summary')
        page.click('#usb-system-folders')
        assert '$RECYCLE.BIN' not in page.inner_text('#list')
        assert 'Music' in page.inner_text('#list')
        page.reload()
        page.wait_for_selector('#list .name')
        assert '$RECYCLE.BIN' not in page.inner_text('#list')
        page.fill('#folder-filter', 'recycle')
        assert '$RECYCLE.BIN' in page.inner_text('#list')
        page.fill('#folder-filter', '')
        page.locator('.file-row').filter(has_text='big.bin').locator('input').click()
        page.click('#copy')
        page.fill('#path', '/data')
        page.click('#go')
        page.wait_for_function('state.path==="/data" && !state.loadingPath')
        assert '$RECYCLE.BIN' in page.inner_text('#list')
        page.click('#paste')
        page.wait_for_timeout(300)
        assert requests and requests[0].get('resume') == ['1'], requests
        for action in ('escape', 'cancel', 'restart'):
            page.click('#paste')
            page.wait_for_selector('#resume-overlay')
            assert page.evaluate("document.activeElement.id") == 'resume-continue'
            if action == 'escape':
                assert not run_axe(page)
                page.keyboard.press('Escape')
            else:
                page.click('#resume-' + action)
            page.wait_for_selector('#resume-overlay', state='hidden')
            page.wait_for_timeout(300)
            if action != 'restart':
                assert len(requests) == 1, requests
            else:
                assert len(requests) == 2 and requests[-1]['resume'] == ['0'], requests
        assert not errors, errors
        print('PASS',view[0],'USB filter, recovery preference, clipboard and focus')
    finally:
        browser.close()
        pw.stop()
