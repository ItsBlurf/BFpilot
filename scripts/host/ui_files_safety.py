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
put("set.part01.rar", b"part1")
put("set.part02.rar", b"part2")
put("pack.zip", b"PK\x05\x06" + bytes(18))
pw, browser, page, errors = session(VIEWPORTS[1])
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
    page.dblclick("#list .file-row:has-text('set.part02.rar') .name")
    page.wait_for_selector("#archive-overlay", state="visible")
    check("set.part02.rar" in page.inner_text("#archive-selection"), "open a later part")
    page.click("#archive-close")
    page.evaluate("() => extractArchives(state.entries.filter(e => e.name.startsWith('set.part')))")
    check(page.evaluate("archiveSelection.length") == 1 and
          page.inner_text("#archive-selection").startswith("1 archive selected:"),
          "related RAR parts queue only once and use the singular label")
    page.click("#archive-close")
    # Several items run as one job on the console, with a question per taken name.
    put("sub-a", b"1")
    put("sub-b", b"2")
    run = "n => executeTransfer(n.verb, state.entries.filter(e => n.names.includes(e.name)), n.to)"
    page.evaluate("p => openPath(p)", FOLDER)
    page.wait_for_selector("#list .file-row:has-text('sub-b')")
    both = {"verb": "copy", "names": ["sub-a", "sub-b"], "to": FOLDER + "/to"}
    asked.clear()
    check(page.evaluate(run, both) and not asked and read("to/sub-a") == b"1" and read("to/sub-b") == b"2",
          f"two files copied as one job {asked}")
    asked.clear()
    answers[:] = [False, True]
    done = page.evaluate(run, both)
    check(done is False and len(asked) == 2 and "sub-a" in asked[0][1], f"asks for each taken name {asked}")
    asked.clear()
    answers[:] = [False, False]
    check(page.evaluate(run, both) is False and len(asked) == 2, "declining everything starts nothing")
    for name in ("sub-a", "sub-b"):
        page.click(f"#list .file-row:has-text('{name}') input[type=checkbox]")
    asked.clear()
    page.evaluate("state.jobTimer = state.jobTimer || setTimeout(() => {}, 0)")   # as during a job
    for wanted in (False, True):
        page.click("#list .file-row:has-text('sub-a') input[type=checkbox]")
        check(page.evaluate("selectedEntries().some(e => e.name === 'sub-a')") is wanted
              and page.is_checked("#list .file-row:has-text('sub-a') input[type=checkbox]") is wanted,
              "a tick during a job is a real selection")
    page.evaluate("state.jobTimer = 0")
    page.evaluate("deleteSelected()")
    check(len(asked) == 1 and read("sub-a") is None and read("sub-b") is None and read("a.sav") == b"new",
          f"selected files deleted as one job {asked}")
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
