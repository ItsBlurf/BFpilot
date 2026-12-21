"""Chrome regression tests for delayed and reordered replies. All requests are local mocks."""

from pathlib import Path
from urllib.parse import urlsplit, parse_qs
from ui_harness import session, VIEWPORTS

a = Path(__file__).resolve().parents[2] / "assets"
pw, b, p, errors = session(VIEWPORTS[0], False)
p.set_default_timeout(2500)
calls = []
held = {}
holding = set()
states = {}
repos = ["first/demo", "next/demo"]
pk = [dict(path="/data/package.pkg", title="NEW", state="same", size=50000)]
titles = [
    dict(
        name="Test game",
        kind="app",
        id="PPSA12345",
        folder="/user/app/PPSA12345",
        base="/user",
    )
]
drives = [
    dict(kind="internal", path="/data", totalBytes=20000, freeBytes=4000, statvfs=True),
    dict(
        kind="usb",
        path="/mnt/usb0",
        label="USB",
        totalBytes=20000,
        freeBytes=1234,
        statvfs=True,
    ),
]


def route(r):
    u = urlsplit(r.request.url)
    k = u.path
    q = parse_qs(u.query)
    if k in ("/", "/icon.png", "/sections.js", "/languages.js"):
        return r.fulfill(path=a / (k[1:] or "files.html"))
    if k == "/features.js":
        return r.fulfill(
            content_type="application/javascript",
            body='window.BFOff=[];window.BFCopy="paste";',
        )
    d = dict(ok=True)
    calls.append((k, q))
    if k in holding:
        held.setdefault(k, []).append(r)
        return
    if k == "/api/fs/places":
        d.update(places=drives)
    if k == "/api/fs/list":
        d.update(
            path="/", entries=[dict(name="test.txt", size=12, mode=511, dir=False)]
        )
    if k == "/api/packages/list":
        d.update(packages=pk, scanning=False)
    if k == "/api/packages/folders":
        d.update(folders=[])
    if k == "/api/payloads/library":
        d.update(payloads=[dict(name="test.elf", size=5678)], https=True)
    if k == "/api/payloads/job":
        d.update(state="idle")
    if k == "/api/payloads/autoload":
        d.update(
            config=dict(
                enabled=False,
                entries=[dict(name="old.elf", enabled=True, delay_ms=0)],
                wait_ms=5000,
            ),
            limits=dict(
                wait_min_ms=1000, wait_max_ms=30000, delay_ms=30000, entries=10
            ),
            run=dict(state="idle", items=[]),
        )
    if k == "/api/payloads/catalogs":
        d.update(
            sources=[
                dict(name="BuiltIn", default=True),
                dict(name="MirrorOne"),
                dict(name="MirrorTwo"),
            ]
        )
    if k == "/api/payloads/catalog":
        d.update(
            payloads=[
                dict(
                    id="tool",
                    name="Tool from " + q["source"][0],
                    filename="tool.elf",
                    category="Helpers",
                )
            ]
        )
    if k == "/api/payloads/autoload/run":
        states["ran"] = (
            "old.elf" if held.get("/api/payloads/autoload/save") else "test.elf"
        )
    if k == "/api/system/processes":
        d.update(processes=[])
    if k == "/api/payloads/github/repos":
        d.update(repos=repos)
    if k == "/api/payloads/github/releases":
        d.update(
            releases=[
                dict(
                    name=q["repo"][0] + " release",
                    tag="v1",
                    assets=[dict(name="app.elf", size=54321)],
                )
            ]
        )
    if k == "/api/storage/titles":
        d.update(titles=titles)
    if k == "/api/storage/uninstall":
        titles.clear()
    if k == "/api/storage/exists":
        d.update(exists=bool(titles))
    if k == "/api/storage/largest":
        d.update(
            results=[dict(path=q["root"][0].rstrip("/") + "/demo.pkg", size=123456)],
            builtAt=12345,
        )
    if k == "/api/fs/ntfs/drives":
        d.update(drives=[])
    if k == "/api/settings/prefs":
        d.update(
            packages=True,
            payloads=True,
            storage=True,
            fan=True,
            copy_mode="paste",
            fullscreen=states.get("fullscreen", False),
        )
    if k == "/api/settings/system":
        d.update(temps=dict(cpu=45, gpu=40), fan=dict(on=True, supported=False))
    if k == "/api/settings/console":
        d.update(firmware="11.60")
    return r.fulfill(json=d)


def wait(n=100):
    p.wait_for_timeout(n)


def tab(k):
    p.click(f'#sections [data-section="{k}"]')
    wait()


def view(k):
    p.click(f'.sx-nav [data-view="{k}"]')
    wait()


def btn(name):
    p.get_by_role("button", name=name, exact=True).first.click()
    wait()


def dialogue(d):
    d.accept()


def go():
    holding.clear()
    p.goto("http://bfpilot.test/")
    wait()


def delay(k):
    holding.add(k)
    return k


def answer(k, **fields):
    held[k].pop().fulfill(json=dict(ok=True, **fields))
    wait()


def button(label):
    return p.get_by_role("button", name=label, exact=True).first


p.route("**/*", route)
p.on("dialog", dialogue)
try:
    go()
    tab("payloads")
    view("github")
    key = delay("/api/payloads/github/repos")
    p.click('[data-key="next/demo"]')
    wait()
    assert not p.locator(".sx-row[data-tag]").count()
    answer(key, repos=repos)
    card = p.locator(".sx-row[data-tag]")
    assert "next/demo" in card.inner_text()
    holding.clear()
    key = delay("/api/payloads/github/releases")
    btn("Refresh")
    btn("Refresh")
    for name in ("Latest", "Older"):
        answer(
            key,
            releases=[dict(name=name, tag="v1", assets=[dict(name="app.elf", size=1)])],
        )
    assert "Latest" in card.inner_text()
    key = delay("/api/payloads/github/download")
    p.remove_listener("dialog", dialogue)

    def dismiss(d):
        d.dismiss()

    p.on("dialog", dismiss)
    card.locator("button").first.click()
    wait()
    held[key].pop().fulfill(
        status=409, json=dict(ok=False, conflict=True, error="File exists")
    )
    wait()
    assert sum(k == key for k, q in calls) == 1
    p.remove_listener("dialog", dismiss)
    p.on("dialog", dialogue)
    go()
    tab("payloads")
    view("catalog")
    btn("MirrorOne")
    key = delay("/api/payloads/catalogs")
    btn("MirrorTwo")
    assert (
        not button("Download").is_visible()
        and not button("Remove this catalog").is_visible()
    )
    held[key].pop().abort()
    wait()
    print("PASS source changes, late GitHub refresh and conflict cancellation")
    go()
    tab("payloads")
    key = delay("/api/payloads/launch")
    btn("Launch")
    button("Launch").evaluate("b=>b.click()")
    wait()
    assert len(held[key]) == 1
    answer(key)
    view("running")
    key = delay("/api/system/processes")
    p.click("#sx-system")
    wait()
    p.click("#sx-system")
    wait()
    answer(key, processes=[])
    answer(
        key,
        processes=[
            dict(name="mock-system.elf", pid=88, kind="system", stoppable=False)
        ],
    )
    assert (
        not p.is_checked("#sx-system")
        and "mock-system" not in p.locator(".sx-rows").inner_text()
    )
    view("autoload")
    btn("Remove")
    btn("Add to the list")
    key = delay("/api/payloads/autoload/save")
    btn("Save")
    assert button("Run now").is_disabled()
    assert not states.get("ran")
    answer(key)
    assert button("Run now").is_enabled()
    btn("Save")
    held[key].pop().fulfill(status=200, content_type="application/json", body='{"ok":')
    wait()
    assert (
        "Saved" not in p.locator("#toast").inner_text()
        and p.locator("#toast").inner_text()
    )
    print("PASS launch, process filter, pending and incomplete saves")
    go()
    tab("storage")
    view("titles")
    btn("Uninstall")
    wait(1300)
    view("overview")
    view("titles")
    assert not titles and not button("Uninstall").is_visible()
    view("files")
    p.click('[data-key="/mnt/usb0"]')
    wait()
    tab("files")
    drives.pop()
    calls.clear()
    tab("storage")
    wait(200)
    assert p.locator('[data-key="/"]').get_attribute("aria-pressed") == "true"
    assert not any("/mnt/usb0" in q.get("root", []) for k, q in calls)
    go()
    key = delay("/api/packages/list")
    tab("packages")
    btn("Scan again")
    answer(key, packages=pk, scanning=False)
    answer(key, packages=[], scanning=False)
    assert "NEW" in p.locator(".sx-cards").inner_text()
    btn("Scan again")
    answer(key, packages=pk, scanning=True)
    btn("Cancel")
    wait(940)
    held[key].pop().abort()
    wait(250)
    assert button("Scan again").is_enabled() and button("Scan network").is_enabled()
    holding.clear()
    view("folders")
    field = p.get_by_label("Folder to scan")
    for w, h in [(390, 844), (844, 390), (1280, 720), (1540, 700), (1920, 1080)]:
        p.set_viewport_size(dict(width=w, height=h))
        field.fill("/data/test")
        field.press("ArrowRight")
        assert button("Add folder").evaluate("b=>b===document.activeElement")
        field.press("Enter")
        wait()
    assert sum(k.endswith("/folders/add") for k, q in calls) == 5
    print("PASS titles, disconnected drives, reordered scans, failed poll and keyboard")
    go()
    tab("settings")
    key = delay("/api/settings/feature")
    p.click("#sx-on-packages")
    wait()
    tab("packages")
    answer(key, message="off")
    assert not p.is_visible('[data-section="packages"]') and not p.is_visible(
        ".sx-cards"
    )
    go()
    tab("settings")
    key = delay("/api/settings/prefs")
    p.click("#sx-full")
    wait()
    holding.clear()
    tab("files")
    tab("settings")
    assert not p.is_visible("#sx-full")
    states["fullscreen"] = True
    answer(key)
    assert p.is_checked("#sx-full")
    assert not errors, errors
    print("PASS preferences and disabled tabs")
finally:
    b.close()
    pw.stop()
