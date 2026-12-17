"""Exit without a console. All HTTP responses and the browser close are simulated."""
from urllib.parse import urlsplit, parse_qs
from ui_harness import Path, VIEWPORTS, session

ASSETS = Path(__file__).resolve().parents[2] / "assets"


def check(screen, lang):
    name, _, _, ua = screen
    pw, browser, page, errors = session(screen, False)
    page.set_default_timeout(4500)
    requests = []
    replies = []

    def answer(route):
        url = urlsplit(route.request.url)
        if url.path in ("/", "/languages.js", "/sections.js", "/icon.png"):
            return route.fulfill(path=ASSETS / (url.path[1:] or "files.html"))
        if url.path == "/features.js":
            return route.fulfill(content_type="application/javascript", body="")
        if url.path == "/api/control/shutdown":
            assert route.request.method == "POST"
            requests.append(parse_qs(url.query))
            code = replies.pop(0)
            if not code:
                return route.abort()
            return route.fulfill(status=code, json={"ok": code == 200, "error": "Autoload is still running"})
        return route.fulfill(json={"entries": [], "places": [], "ok": True})

    try:
        page.route("**/*", answer)
        page.add_init_script("""window.close = () => { window.closedByApp = true; };
          window.confirm = () => window.choices.shift();
          window.alert = (msg) => { window.errorMessage = msg; };
          localStorage.setItem('bfpilot:lang:v1', '%s');""" % lang)
        page.goto("http://127.0.0.1:18746/")
        page.wait_for_function("lang => document.documentElement.lang === lang && !!window.BF", arg=lang)
        label = page.inner_text("#terminate-top")

        def press(choices, codes):
            replies.extend(codes)
            page.evaluate("choices => {window.choices=choices; window.errorMessage=''}", choices)
            page.click("#terminate-top")
            page.wait_for_function("!document.getElementById('terminate-top') || !document.getElementById('terminate-top').disabled")
            assert not replies

        press([False], [])
        assert not requests
        for decisions, outcomes in (([True], [0]), ([True], [500]), ([True, False], [409])):
            press(decisions, outcomes)
            assert page.inner_text("#terminate-top") == label
            assert bool(page.evaluate("window.errorMessage")) == (outcomes != [409])
            assert not page.evaluate("window.closedByApp")
        press([True, True], [409, 200])
        assert all(("home" in r) == bool(ua) for r in requests)
        assert len(requests) == 5 and requests[-1]["force"] == ["1"] and not any("force" in r for r in requests[:-1])
        assert bool(page.evaluate("window.closedByApp")) == bool(ua)
        msg = page.inner_text("body")
        assert "BFpilot" in msg and ("PS" in msg) == bool(ua), msg
        assert (lang == "en") == msg.startswith("BFpilot has closed."), msg
        assert not errors, errors
        print("PASS", name, lang, msg)
    finally:
        browser.close()
        pw.stop()


for viewport in (VIEWPORTS[0], VIEWPORTS[3], VIEWPORTS[4]):
    for language in ("en", "de", "fr", "it", "ar"):
        check(viewport, language)
