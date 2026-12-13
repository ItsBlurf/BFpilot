"""Browser checks: upload questions, leave-page warning, extract on open.

Usage: python scripts/host/ui_files_safety.py (server as for ui_sections.py)
"""
import sys
import time
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ui_harness import URL, VIEWPORTS, session  # noqa: E402

failures = []
FOLDER = f"/data/ask{int(time.time())}"


def check(ok, label):
    print(("ok   " if ok else "FAIL ") + label, flush=True)
    if not ok:
        failures.append(label)


def put(name, data):
    query = urllib.parse.urlencode({"path": FOLDER, "filename": name})
    urllib.request.urlopen(urllib.request.Request(URL + "api/fs/upload?" + query, data=data)).read()


def read(name):
    try:
        return urllib.request.urlopen(URL + "fs" + FOLDER + "/" + name).read()
    except OSError:
        return None


put("a.sav", b"old")
put("pack.zip", b"PK\x05\x06" + bytes(18))
pw, browser, page, errors = session(VIEWPORTS[0])
asked, answers = [], []


def dialog(d):
    asked.append((d.type, d.message))
    d.accept() if (answers.pop(0) if answers else True) else d.dismiss()


def upload(files, *replies):
    asked.clear()
    answers[:] = replies
    page.set_input_files("#file-picker", [{"name": n, "mimeType": "application/octet-stream", "buffer": b} for n, b in files])
    page.wait_for_timeout(1500)


try:
    page.on("dialog", dialog)
    page.goto(URL, wait_until="load")
    page.wait_for_selector("#list .file-row", timeout=10000)
    page.evaluate("p => openPath(p)", FOLDER)
    page.wait_for_selector("#list .file-row:has-text('a.sav')")
    upload([("a.sav", b"new"), ("b.sav", b"b")], False, False)
    check(len(asked) == 2 and "a.sav" in asked[0][1] and "Replace it?" in asked[0][1], f"asks before replacing {asked}")
    check(read("a.sav") == b"old" and read("b.sav") is None, "cancel uploads nothing")
    upload([("a.sav", b"new"), ("b.sav", b"b")], False, True)
    check(read("a.sav") == b"old" and read("b.sav") == b"b", "keep existing uploads only the new file")
    upload([("a.sav", b"new")], True)
    check(len(asked) == 1 and read("a.sav") == b"new", "yes replaces the file")
    upload([("c.sav", b"c")])
    check(not asked and read("c.sav") == b"c", "no question for new files")
    page.dblclick("#list .file-row:has-text('pack.zip') .name")
    page.wait_for_timeout(400)
    check(page.is_visible("#archive-overlay") and "pack.zip" in page.inner_text("#archive-selection"),
          "opening an archive shows the extract dialog")
    page.click("#archive-close")
    asked.clear()
    page.reload(wait_until="load")
    check(not asked, "no warning when nothing is running")
    page.wait_for_selector("#list .file-row", timeout=10000)
    page.click("body")
    page.evaluate("state.pageQueue = true")
    page.reload(wait_until="load")
    check([a[0] for a in asked] == ["beforeunload"], "warns before leaving during a multi-item job")
    check(not errors, f"no page errors {errors}")
finally:
    browser.close()
    pw.stop()
    urllib.request.urlopen(urllib.request.Request(URL + "api/fs/delete", data=urllib.parse.urlencode(
        {"path": FOLDER, "recursive": 1}).encode())).read()
print("FAILURES:", len(failures))
sys.exit(1 if failures else 0)
