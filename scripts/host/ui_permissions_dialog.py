"""Offline checks for all permission buttons, languages and compact layouts."""

from pathlib import Path
from urllib.parse import urlsplit, parse_qs

from ui_harness import session

assets = Path(__file__).resolve().parents[2] / "assets"
pw, b, p, errors = session(("phone", 390, 844, None), False)
p.set_default_timeout(4000)
sent = []


def handler(r):
    x = urlsplit(r.request.url).path
    if x in ("/", "/sections.js", "/languages.js", "/icon.png"):
        return r.fulfill(path=assets / (x[1:] or "files.html"))
    if x == "/features.js":
        return r.fulfill(
            content_type="application/javascript",
            body='window.BFOff=[];window.BFCopy="both";',
        )
    res = {"ok": True}
    if x == "/api/fs/list":
        res["entries"] = [
            dict(name=n, dir=True, size=0, mode=0)
            for n in ("First", "Long-" + "X" * 135)
        ]
    if x == "/api/fs/chmod":
        sent.append(parse_qs(r.request.post_data))
        return r.fulfill(
            status=403,
            json={
                "ok": False,
                "verified": 3,
                "skipped": 2,
                "error": "Permission denied",
            },
        )
    if x == "/api/settings/prefs":
        res.update(text_size="normal", copy_mode="both")
    if x == "/api/settings/system":
        res.update(fan=dict(on=False, supported=False), temps={})
    return r.fulfill(json=res)


p.route("**/*", handler)


def show():
    rows = p.locator("#list .file-row:not(.parent) input[type=checkbox]")
    rows.last.check()
    if not p.is_visible("#chmod"):
        p.click("#more-menu summary")
    p.click("#chmod")
    p.wait_for_selector("#chmod-octal")


try:
    p.goto("http://127.0.0.1:18785/#/data")
    for lang in ("en", "de", "fr", "it", "ar"):
        p.evaluate("lang=>localStorage.setItem('bfpilot:lang:v1',lang)", lang)
        p.reload()
        p.wait_for_function("lang=>document.documentElement.lang===lang", arg=lang)
        show()
        assert p.input_value("#chmod-octal") == "0000"
        assert p.evaluate("""()=>{const el=document.querySelector('#chmod-modal-target');
    const left=i=>{const r=document.createRange();r.setStart(el.firstChild,i);r.setEnd(el.firstChild,i+1);return r.getBoundingClientRect().left};
    return el.textContent.startsWith('/data/') && left(0)<left(1);
  }""")
        for bit in ["ur", "uw", "ux", "gr", "gw", "gx", "or", "ow", "ox"]:
            p.check("#chmod-" + bit)
        assert p.input_value("#chmod-octal") == "0777"
        for preset in ("0755", "0644", "0444", "0777"):
            p.click('[data-mode="' + preset + '"]')
            assert p.input_value("#chmod-octal") == preset
        for size in ("normal", "large", "xlarge"):
            p.evaluate("s=>BFText.set(s)", size)
            for w, h in [(320, 568), (844, 390), (960, 540), (1540, 700)]:
                p.set_viewport_size({"width": w, "height": h})
                p.wait_for_timeout(70)
                for id in ["chmod-recursive", "chmod-modal-apply", "chmod-modal-close"]:
                    node = p.locator("#" + id)
                    node.scroll_into_view_if_needed()
                    box = node.bounding_box()
                    assert (
                        box["x"] >= 0
                        and box["x"] + box["width"] <= w
                        and box["y"] >= 0
                        and box["y"] + box["height"] <= h
                    ), (lang, w, size, id, box)
                    node.click(trial=True, timeout=1200)
        p.click("#chmod-modal-close")
        p.locator("#list .file-row:not(.parent) input[type=checkbox]").first.check()
        p.locator(".mode-clickable").last.click()
        assert "2" in p.inner_text("#chmod-modal-target")
        p.check("#chmod-recursive")
        p.click("#chmod-modal-apply")
        p.wait_for_selector("#chmod-overlay", state="hidden")
        message = p.inner_text("#toast")
        print(lang, len(sent), message)
        assert "3" in message and "2" in message and "First" in message
        assert sent[-1]["recursive"] == ["1"] and sent[-1]["mode"] == ["0755"]
    assert len(sent) == 5 and not errors
    print("PASS 60 layouts and refusal in all five languages")
finally:
    b.close()
    pw.stop()
