"""Exercise permission controls against the real server and read every entry back.

Run with the usual isolated Linux browser harness. For an explicitly approved
console run, set BFPILOT_URL, BF_ALLOW_PS5_WRITE=1 and BF_PERMISSIONS_ROOT to
a new /data/test/bfpilot-chmod-<unique suffix> recorded before this test.
The script owns and removes only the newly created test folder.
"""
import json
import os
import re
import secrets
import time
from urllib.error import HTTPError
from urllib.parse import parse_qs, quote, urlencode, urlsplit
from urllib.request import Request, urlopen

from ui_harness import URL, VIEWPORTS, session


def scratch_path():
    base = urlsplit(URL)
    if (not __debug__ or base.scheme != 'http' or not base.hostname or
            base.path != '/' or base.query or base.fragment):
        raise SystemExit('Use Python without -O and an HTTP server URL ending in /')
    if base.hostname in ('127.0.0.1', 'localhost', '::1') and not os.getenv('BF_PERMISSIONS_ROOT'):
        return '/data/bfpilot-chmod-' + secrets.token_hex(8)
    path = os.getenv('BF_PERMISSIONS_ROOT', '')
    if os.getenv('BF_ALLOW_PS5_WRITE') != '1' or not re.fullmatch(r'/data/test/bfpilot-chmod-[a-zA-Z0-9-]{6,64}', path):
        raise SystemExit('Console run requires explicit write permission and a unique scratch folder')
    return path


def api(route, data=None, **query):
    if isinstance(data, dict):
        data = urlencode(data).encode()
    url = URL + 'api/' + route + ('?' + urlencode(query) if query else '')
    with urlopen(Request(url, data=data, headers={'X-BFpilot-Action': 'page'}), timeout=30) as response:
        result = json.load(response)
    assert result.get('ok', True), (route, result)
    return result


def absent(path):
    try:
        api('fs/stat', path=path)
    except HTTPError as exc:
        if exc.code == 404:
            return True
        raise
    return False


def cleanup(root):
    assert not api('fs/job/status')['busy'], 'Another job is active. Inspect ' + root
    api('fs/delete', {'path': root, 'recursive': '1'})
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        job = api('fs/job/status')
        if not job['busy']:
            assert not job.get('error') and absent(root), ('cleanup', root, job)
            print('PASS removed test folder', root)
            return
        time.sleep(.1)
    raise TimeoutError('Check cleanup of ' + root)


def make_tree(root):
    directories = ['Tree', 'Tree/Empty', 'Tree/Été #1', 'Sibling', 'Sibling/Inside', 'Untouched']
    files = ['Loose.txt', 'Sibling/Inside/note.txt', 'Untouched/control.txt', 'Tree/root.txt']
    path = 'Tree/Été #1'
    for i in range(8):
        files.extend([path + '/résumé & 100%.txt', path + '/ملف.txt'])
        path += '/level-' + str(i)
        directories.append(path)
    files.append(path + '/last.dat')
    for name in directories:
        api('fs/mkdir', path=root + '/' + name)
    for name in files:
        folder, _, leaf = (root + '/' + name).rpartition('/')
        api('fs/upload', name.encode(), path=folder, filename=leaf)
    return directories, files


def snapshot(root, directories, files):
    modes = {}
    for folder in [''] + directories:
        prefix = folder + '/' if folder else ''
        listing = api('fs/list', path=root + '/' + folder if folder else root)
        for item in listing['entries']:
            name = prefix + item['name']
            assert item['dir'] == (name in directories), name
            modes[name] = item['mode'] & 0o7777
    assert set(modes) == set(directories + files), set(modes) ^ set(directories + files)
    return modes


def exercise(root, directories, files):
    expected = snapshot(root, directories, files)
    pw, browser, page, errors = session(VIEWPORTS[3], False)
    page.set_default_timeout(15000)
    changes = []

    def record(response):
        if urlsplit(response.url).path == '/api/fs/chmod':
            changes.append(response)

    def verify(label):
        actual = snapshot(root, directories, files)
        mismatches = [(path, oct(value), oct(actual[path])) for path, value in expected.items()
                      if actual[path] != value]
        assert not mismatches, (label, mismatches)
        print('PASS', label, '-', len(actual), 'items checked', flush=True)

    def ready():
        page.wait_for_function('path => state.path === path && !state.loadingPath', arg=root)
        page.wait_for_selector('#list .file-row .name')

    def row(name):
        label = page.locator('.name', has_text=re.compile('^' + re.escape(name) + '$'))
        return page.locator('#list .file-row').filter(has=label)

    def open_dialog(targets, toolbar=False):
        ready()
        if toolbar:
            for name in targets:
                row(name).locator('input[type=checkbox]').check()
            if not page.is_visible('#chmod'):
                page.click('#more-menu summary')
            page.click('#chmod')
        else:
            row(targets[0]).locator('.mode-clickable').click()
        page.wait_for_selector('#chmod-octal')
        assert page.is_visible('#chmod-recursive') == any(name in directories for name in targets)
        assert not page.is_checked('#chmod-recursive')
        if len(targets) == 1:
            assert int(page.input_value('#chmod-octal'), 8) == expected[targets[0]]

    def apply(targets, mode, recursive, *, preset=False, toolbar=False):
        open_dialog(targets, toolbar)
        if preset:
            page.click('.chmod-preset[data-mode="' + mode + '"]')
        else:
            page.focus('#chmod-octal')
            page.keyboard.press('Control+a')
            page.keyboard.type(mode)
        value = int(mode, 8)
        assert int(page.input_value('#chmod-octal'), 8) == value, 'Mode changed while typing ' + mode
        for bit, name in enumerate(('ox', 'ow', 'or', 'gx', 'gw', 'gr', 'ux', 'uw', 'ur')):
            assert page.is_checked('#chmod-' + name) == bool(value & (1 << bit)), name
        if recursive:
            page.check('#chmod-recursive')
        page.locator('#chmod-modal-apply').scroll_into_view_if_needed()
        assert page.locator('#chmod-modal-apply').evaluate(
            'el => { const r = el.getBoundingClientRect(); return r.top >= 0 && r.bottom <= innerHeight; }')
        start = len(changes)
        page.click('#chmod-modal-apply')
        page.wait_for_selector('#chmod-overlay', state='hidden')
        ready()
        counts = {}
        for target in targets:
            affected = [name for name in expected if name == target or
                        (recursive and name.startswith(target + '/'))]
            counts[root + '/' + target] = len(affected)
            for name in affected:
                expected[name] = value
        responses = changes[start:]
        assert len(responses) == len(targets), (targets, len(responses))
        for response in responses:
            assert response.request.method == 'POST'
            fields = parse_qs(response.request.post_data)
            assert int(fields['mode'][0], 8) == value
            data = response.json()
            assert response.ok and data['ok'] and data['skipped'] == 0, data
            assert data['verified'] == counts.pop(fields['path'][0]), data
        assert not counts
        verify(f'{targets} mode {mode} recursive={recursive}')

    try:
        page.on('response', record)
        page.goto(URL + '#' + quote(root, safe=''))
        open_dialog(['Tree'])
        for invalid in ('', '7', '78', '0888', '00000'):
            page.fill('#chmod-octal', invalid)
            assert not page.is_enabled('#chmod-modal-apply'), invalid
        page.check('#chmod-recursive')
        page.click('.chmod-preset[data-mode="0444"]')
        page.check('#chmod-uw')
        assert page.input_value('#chmod-octal') == '0644'
        page.click('#chmod-modal-cancel')
        assert not changes
        verify('cancel before applying')
        apply(['Tree'], '0750', True)
        # A restrictive directory mode must remain recoverable. The isolated
        # endpoint tests also cover unreadable children independently.
        apply(['Tree'], '0700', True)
        apply(['Tree'], '0777', False, preset=True)
        # Parent already 0777. The child modes must still change.
        apply(['Tree'], '777', True)
        apply(['Loose.txt'], '0000', False)
        apply(['Loose.txt'], '0644', False, preset=True)
        apply(['Tree', 'Sibling', 'Loose.txt'], '0755', True, toolbar=True, preset=True)
        page.reload()
        ready()
        assert row('Tree').locator('.mode').inner_text() == '0755'
        verify('reopen')
        page.set_viewport_size({'width': 844, 'height': 390})
        page.evaluate("window.BFText.set('xlarge')")  # ephemeral browser only
        apply(['Tree'], '0777', True, toolbar=True)
        page.click('#refresh')
        ready()
        verify('short landscape and refresh')
        assert not errors, errors
        for name in files:
            with urlopen(URL + 'fs' + quote(root + '/' + name), timeout=15) as response:
                assert response.read(1024) == name.encode(), name
        print('PASS file contents unchanged')
    finally:
        browser.close()
        pw.stop()


if __name__ == '__main__':
    root = scratch_path()
    status = api('status')
    assert not any(status.get(key) for key in ['fileJobBusy', 'pkgBusy', 'tileBusy'])
    before = api('settings/prefs')
    assert absent(root), 'Refusing to reuse ' + root
    print('Creating', root, flush=True)
    api('fs/mkdir', path=root)
    try:
        exercise(root, *make_tree(root))
    finally:
        cleanup(root)
    assert api('settings/prefs') == before and api('status')['pid'] == status['pid']
    print('PASS unchanged preferences and process')
