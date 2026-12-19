#!/usr/bin/env python3
"""Fullscreen against a made-up system menu. The scripts in it are random bytes
plus the short code shapes src/fullscreen.c looks for; nothing of Sony's.
Usage: test_fullscreen.py FIXTURE FAKE_DIR (the host server must be running)"""
import json
import os
import random
import struct
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

FAKE, BASE, MB = sys.argv[2], "http://127.0.0.1:5905", 1 << 20
MENU = os.path.join(FAKE, "menu.bin")
failures = []


def check(cond, label):
    print(("ok   " if cond else "FAIL ") + label, flush=True)
    if not cond:
        failures.append(label)


def post(route, action="extras", **args):
    r = urllib.request.Request(BASE + route + "?" + urllib.parse.urlencode(args), data=b"", method="POST")
    if action:
        r.add_header("X-BFpilot-Action", action)
    try:
        with urllib.request.urlopen(r, timeout=30) as x:
            return x.status, json.loads(x.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())


def lines(name):
    p = os.path.join(FAKE, name)
    return open(p).read().splitlines() if os.path.exists(p) else []


def h(text):
    return bytes.fromhex(text)


LINK = h("846a03016d01d00100006d0704060000850004")
HEIGHT = h("3d0103fe6d032a0300003d01039603033e0301fa3e03013d")
MAX_W = h("6a08016a02036d01d8060000a643080108000898" "3a000230")
MAX_H = h("6a08016a01026d0272010000a643080108000898" "3a000230")
SQUARE = h("8e0a029007017401" "5a012e010000" "350001061b824f00000174005a00")
rnd = random.Random(5)


def bundle(size, *parts):
    body = bytearray(rnd.randbytes(size))
    for at, code in parts:
        body[at:at + len(code)] = code
    return bytes(body)


def menu(bundles, steps=40):
    """bundles: {step: script}. Each starts 16 KB into its 1 MB step."""
    with open(MENU, "wb") as f:
        f.truncate(steps * MB)
        for step, body in bundles.items():
            f.seek(step * MB + 0x4000)
            f.write(b"RNPSHEDR" + struct.pack("<8I", 2, 464, 1, 2, 3, 0xb30, (len(body) + 15) & ~15, len(body)))
            f.seek(step * MB + 0x4000 + 0xb30)
            f.write(body)


EDGE = 256 * 1024  # patterns across and at the edges of the module's read size
A = {"w": EDGE - 9, "h": EDGE + 200, "mw": 70001, "mh": 2 * EDGE - 31 - 24}
link = bundle(700001, (A["w"], LINK), (A["h"], HEIGHT), (A["mw"], MAX_W), (A["mh"], MAX_H))
B_SQ = 500003 - len(SQUARE)  # the very last bytes
browser = bundle(500003, (1000, MAX_W), (2000, MAX_H), (B_SQ, SQUARE))
other = bundle(300000)


def values(name="menu.bin", a=3, b=9):
    d = open(os.path.join(FAKE, name), "rb").read()
    A0, B0 = a * MB + 0x4000 + 0xb30, b * MB + 0x4000 + 0xb30
    two = lambda at: d[at] | d[at + 1] << 8
    return [two(A0 + A["w"] + 12), two(A0 + A["h"] + 6), two(A0 + A["mw"] + 8), d[A0 + A["mh"] + 5], d[B0 + B_SQ + 4]]


NORMAL, OPEN, AFTER = [1540, 810, 1752, 2, 7], [1920, 1080, 1920, 1, 3], [1540, 810, 1920, 1, 3]


def page(after=.4):
    threading.Timer(after, lambda: post("/api/settings/fullscreen/ready")).start()


procs = os.path.join(FAKE, "procs.txt")
kept = open(procs).read() if os.path.exists(procs) else ""
open(procs, "w").write(kept.replace("SceShellUI", "OldMenu") + "59 1 0 900000 SceShellUI stuck 1\n")

menu({0: other, 3: link, 9: browser})
check(values() == NORMAL, "the made-up menu starts untouched")
check(post("/api/settings/fullscreen", action="", on=1)[0] == 403, "needs the action header")
check([post("/api/settings/fullscreen", **a)[0] for a in ({}, {"on": 2}, {"on": "yes"})] == [400] * 3
      and not lines("uri.log"), "bad requests open nothing")
page()
s, j = post("/api/settings/fullscreen", on=1, view="files", path="/data/My & Größe?#")
check(s == 200, f"fullscreen opens {s} {j}")
check(values("menu-at-open.bin") == OPEN, f"all five numbers are set while the link opens {values('menu-at-open.bin')}")
check(values() == AFTER, f"the link's own size is put back afterwards {values()}")
q = urllib.parse.parse_qs(lines("uri.log")[-1].split("?", 1)[1])
param = json.loads(q["param"][0])
asked = urllib.parse.urlsplit(param["url"])
check(q["type"] == ["ActionCardWebBrowser"] and param["hideHeader"] and not param["enableSplitScreen"]
      and asked.netloc == "127.0.0.1:5905" and asked.query == "fullscreen=1&view=files"
      and urllib.parse.unquote(asked.fragment) == "/data/My & Größe?#", f"the link carries this page and folder {param}")
check(lines("menu_pauses.log") == ["5", "2"], f"the menu pauses twice, for five and two numbers {lines('menu_pauses.log')}")
page()
check(post("/api/settings/fullscreen", on=1)[0] == 200 and lines("menu_pauses.log")[2:] == ["2", "2"],
      "a second time only the two temporary numbers change, there and back")
page()
s, j = post("/api/settings/fullscreen", on=0, view="settings")
param = json.loads(urllib.parse.parse_qs(lines("uri.log")[-1].split("?", 1)[1])["param"][0])
check(s == 200 and "hideHeader" not in param and param["enableSplitScreen"] is False and "fullscreen=0" in param["url"]
      and len(lines("menu_pauses.log")) == 4, "back to the window changes no memory")

# Two requests at once, and a page that never comes.
slow = []
t = threading.Thread(target=lambda: slow.append(post("/api/settings/fullscreen", on=1)))
t0 = time.time()
t.start()
time.sleep(.5)
check(post("/api/settings/fullscreen", on=1)[0] == 409, "a second request while opening is refused")
t.join()
check(slow[0][0] == 500 and 7 < time.time() - t0 < 12 and values() == AFTER, f"no page: reported and sizes put back {slow[0]}")

# Simulate the menu becoming read-only while the new page opens.
readonly = os.path.join(FAKE, "menu_readonly")
def refuse_restore():
    open(readonly, "w").close()
    post("/api/settings/fullscreen/ready")

threading.Timer(.5, refuse_restore).start()
s, j = post("/api/settings/fullscreen", on=1)
os.remove(readonly)
check(s == 500 and "restore" in j["error"] and values() == OPEN, "failed menu restore is never reported as success")

# The menu restarted: a new process with fresh memory at other places.
open(procs, "w").write("77 1 0 900000 SceShellUI stuck 1\n")
menu({1: browser, 12: other, 14: link})
page()
check(post("/api/settings/fullscreen", on=1)[0] == 200 and values(a=14, b=1) == AFTER, "a restarted menu is found again")

# Same process, but the memory holds something else now: look again, do not write there.
menu({2: link, 5: browser})
page()
check(post("/api/settings/fullscreen", on=1)[0] == 200 and values(a=2, b=5) == AFTER, "moved scripts are found again")


# A cold boot can leave more than 32 empty steps before either bundle.
menu({85: link, 126: browser}, steps=128)
page()
check(post("/api/settings/fullscreen", on=1)[0] == 200 and values(a=85, b=126) == AFTER,
      "long empty gaps before and between scripts do not hide a valid menu")


def refused(label, bundles, code=501, steps=40):
    menu(bundles, steps)
    before, n, w = open(MENU, "rb").read(), len(lines("uri.log")), len(lines("menu_pauses.log"))
    s, j = post("/api/settings/fullscreen", on=1)
    if code == 501:
        check("Keep using this window" in j.get("error", ""), "no unsupported firmware claim")
    check(s == code and open(MENU, "rb").read() == before and len(lines("uri.log")) == n
          and len(lines("menu_pauses.log")) == w, f"{label} {s} {j.get('error')}")


split = os.path.join(FAKE, "menu_split")
open(split, "w").close()
for a, b in [(2, 9), (3, 22)]:
    menu({a: link, b: browser})
    page()
    check(post("/api/settings/fullscreen", on=1)[0] == 200 and values(a=a, b=b) == AFTER,
          f"split menu with scripts in smaller or separate parts {a}, {b}")
refused("duplicate across menu parts", {1: link, 6: browser, 32: link})
os.remove(split)

# Keep the large fixture sparse. A prefix ending at slot 511 is ambiguous.
menu({1: link, 512: browser}, steps=520)
page()
check(post("/api/settings/fullscreen", on=1)[0] == 200, "valid script beyond slot 511")
for steps, extra in ((520, {515: link}), (4097, {})):
    menu({3: link, 9: browser, **extra}, steps=steps)
    pauses = len(lines("menu_pauses.log"))
    check(post("/api/settings/fullscreen", on=1)[0] == 501 and len(lines("menu_pauses.log")) == pauses,
          f"late duplicate or incomplete search leaves menu alone ({steps})")
refused("empty menu: nothing is touched", {})
refused("unrecognized menu: nothing is touched", {3: other, 9: browser})
menu({0: link, 1: browser, 39: other})
with open(MENU, "r+b") as f:
    f.seek(39 * MB + 0x4000 + 9 * 4)
    f.write(struct.pack("<I", MB))
check(post("/api/settings/fullscreen", on=1)[0] == 501 and values(a=0, b=1) == NORMAL,
      "a truncated bundle cannot cause an out-of-range read or a partial change")
refused("duplicate beyond a blank gap: nothing is touched", {1: link, 3: browser, 38: link})
refused("too many bundles: never use a partial result", {0: link, 1: browser, **dict.fromkeys(range(2, 65), b"x")}, steps=65)
refused("one missing number: nothing is touched", {3: bundle(400000, (10, LINK), (200, MAX_W), (300, MAX_H)), 9: browser})
refused("a doubled number: nothing is touched", {3: bundle(400000, (10, LINK), (200, MAX_W), (300, MAX_H), (400, HEIGHT), (500, HEIGHT)), 9: browser})
refused("the same script twice: nothing is touched", {3: link, 9: browser, 12: link})
open(os.path.join(FAKE, "menu_readonly"), "w").close()
menu({3: link, 9: browser})
n = len(lines("uri.log"))
check(post("/api/settings/fullscreen", on=1)[0] == 500 and values() == NORMAL and len(lines("uri.log")) == n, "a refused write opens nothing")
os.remove(os.path.join(FAKE, "menu_readonly"))
open(os.path.join(FAKE, "uri_fail"), "w").close()
check(post("/api/settings/fullscreen", on=1)[0] == 500 and values() == AFTER, f"a refused link puts the sizes back {values()}")
os.remove(os.path.join(FAKE, "uri_fail"))
open(procs, "w").write(kept.replace("SceShellUI", "OldMenu"))
check(post("/api/settings/fullscreen", on=1)[0] == 500, "no menu running is reported")
open(procs, "w").write(kept)
for n in ("menu.bin", "menu-at-open.bin"):
    os.remove(os.path.join(FAKE, n))
print(f"\n{len(failures)} failures")
sys.exit(1 if failures else 0)
