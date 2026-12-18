#!/usr/bin/env python3
"""Host test for the optional GitHub-only DNS setting.

The server runs with BFPILOT_TEST_SYSTEM_DNS_FAIL (the console's DNS fails,
as with DNS 127.0.0.1) and BFPILOT_TEST_DNS_SERVER (fake_dns.py instead of
1.1.1.1/8.8.8.8). Usage: test_github_dns.py DNS_LOG
"""
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request

BASE = "http://127.0.0.1:5905"
LOG = sys.argv[1]
failures = []


def check(cond, label):
    print(("ok   " if cond else "FAIL ") + label, flush=True)
    if not cond:
        failures.append(label)


def call(route, post=False, action="extras", **args):
    url = BASE + route + ("?" + urllib.parse.urlencode(args) if args else "")
    req = urllib.request.Request(url, data=b"" if post else None, method="POST" if post else "GET")
    if action:
        req.add_header("X-BFpilot-Action", action)
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def asked():
    try:
        return open(LOG).read().split()
    except FileNotFoundError:
        return []


def reset():
    open(LOG, "w").close()


# Off (the default): nothing is looked up, and GitHub still answers here
# because the test maps its hosts to the fixture.
reset()
with urllib.request.urlopen(BASE + "/", timeout=5) as r:
    check(r.status == 200 and b"BFpilot" in r.read(), "local page opens on numeric loopback during DNS failure")
check(call("/api/payloads/library")[0] == 200 and asked() == [], "local library needs no public DNS")
s, j = call("/api/settings/system")
check(s == 200 and j["github_dns"]["enabled"] is False and j["github_dns"]["servers"] == ["1.1.1.1", "8.8.8.8"],
      "off by default, servers reported")
s, j = call("/api/payloads/github/releases", repo="fixture/payloads", refresh=1)
check(s == 200 and asked() == [], "off: no lookups")

s, j = call("/api/settings/github-dns", post=True, action=None, enabled=1)
check(s == 403, "turning it on needs the action header")
s, j = call("/api/settings/github-dns", post=True, enabled=1)
check(s == 200 and call("/api/settings/system")[1]["github_dns"]["enabled"] is True, "turned on")

# On: GitHub's API host is looked up through the fake public server. Its
# spoofed-id reply is ignored; the CNAME chain resolves.
reset()
s, j = call("/api/payloads/github/releases", repo="fixture/payloads", refresh=1)
check(s == 200 and j.get("releases"), "on: release list loads")
check("api.github.com" in asked(), "on: api.github.com looked up")
last = call("/api/settings/system")[1]["github_dns"]["last"]
check(last.startswith("api.github.com: 127.0.0.1 ("), "ignored wrong ID, question and unrelated address, followed CNAME")

# The built-in catalog's GitHub Pages host is allowed; other catalog hosts are never looked up.
reset()
s, j = call("/api/payloads/catalog", source=0, refresh=1)
check(s == 200 and "itsplk.github.io" in asked(), "built-in catalog host looked up")
reset()
s, j = call("/api/payloads/catalogs")
other = [i for i, c in enumerate(j["sources"]) if "catalog.example" in c["url"]]
if not other:
    _, j = call("/api/payloads/catalogs/add", post=True, url="https://catalog.example/array.json", name="Array")
    other = [i for i, c in enumerate(j["sources"]) if "catalog.example" in c["url"]]
s, j = call("/api/payloads/catalog", source=other[0], refresh=1)
check(s == 200 and j.get("payloads") and all("example" not in n for n in asked()),
      "non-GitHub catalog loads through the console's DNS path, never looked up")

# Failures are reported, not hidden: a missing name and a blocked-style answer.
for url, want in (("https://codeload.github.com/x/payloads_v2.json", "no such name"),
                  ("https://raw.githubusercontent.com/x/y/payloads_v2.json", "failed")):
    s, j = call("/api/payloads/catalogs/add", post=True, url=url, name="DNS test")
    idx = [i for i, c in enumerate(j.get("sources", [])) if c["url"] == url]
    check(s == 200 and idx, "catalog added: " + url)
    if idx:
        s2, j2 = call("/api/payloads/catalog", source=idx[0], refresh=1)
        err = j2.get("error", "")
        check(not j2.get("payloads") and "GitHub-only DNS could not look up" in err and want in err,
              "clear error for " + url.split("/")[2] + ": " + err)
        call("/api/payloads/catalogs/remove", post=True, index=idx[0])

# Off again: no more lookups; the console-DNS error names the setting.
s, j = call("/api/settings/github-dns", post=True, enabled=0)
reset()
s, j = call("/api/payloads/github/releases", repo="fixture/payloads", refresh=1)
check(asked() == [], "off again: no lookups")

print(f"{len(failures)} failures")
sys.exit(1 if failures else 0)
