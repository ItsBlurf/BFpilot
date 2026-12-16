#!/usr/bin/env python3
"""Build a fake PS5 file tree for BFpilot's host (Linux) test server.

Usage: make_fixture.py ROOT [--all-features]
Creates ROOT/{data,user,mnt,system_data}. run_host.sh mounts them over the
real paths in a private mount namespace. Tests only; nothing here is shipped.
"""
import json
import os
import struct
import sys
import zlib


def png(rgb=(40, 120, 200), size=8):
    raw = b"".join(b"\x00" + bytes(rgb) * size for _ in range(size))
    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def make_pkg(path, content_id, title, version, content_type=0x1A, pad=0):
    """A minimal CNT package that BFpilot's header and details parsers accept."""
    param = json.dumps({"titleId": content_id[7:16], "contentId": content_id,
                        "contentVersion": version, "titleName": title,
                        "applicationCategoryType": 0}).encode()
    icon = png()
    header_size = 0x1000
    table_off = header_size
    entries = [(0x2000, param), (0x1200, icon)]
    data_off = table_off + 0x20 * len(entries)
    table = b""
    blobs = b""
    for eid, blob in entries:
        off = data_off + len(blobs)
        table += struct.pack(">I12xII8x", eid, off, len(blob))
        blobs += blob
    body = table + blobs + b"\x00" * pad
    total = header_size + len(body)
    hdr = bytearray(header_size)
    struct.pack_into(">I", hdr, 0, 0x7F434E54)
    struct.pack_into(">I", hdr, 0x10, len(entries))
    struct.pack_into(">I", hdr, 0x18, table_off)
    hdr[0x40:0x40 + len(content_id)] = content_id.encode()
    struct.pack_into(">I", hdr, 0x74, content_type)
    struct.pack_into(">Q", hdr, 0x430, total)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(bytes(hdr) + body)


def installed(root, base, tid, title, version, app_size=0, patch=None, addons=()):
    """An installed title: app folder, optional patch/add-ons, appmeta param.json."""
    app = os.path.join(root, base, "app", tid)
    os.makedirs(app, exist_ok=True)
    with open(os.path.join(app, "app.pkg"), "wb") as f:
        f.truncate(app_size)
    meta = os.path.join(root, base, "appmeta", tid)
    os.makedirs(meta, exist_ok=True)
    with open(os.path.join(meta, "param.json"), "w") as f:
        json.dump({"titleId": tid, "contentId": f"UP0000-{tid}_00-FIXTURE000000001",
                   "contentVersion": version,
                   "localizedParameters": {"defaultLanguage": "en-US",
                                           "en-US": {"titleName": title}}}, f)
    with open(os.path.join(meta, "icon0.png"), "wb") as f:
        f.write(png((200, 80, 40)))
    if patch:
        p = os.path.join(root, base, "patch", tid)
        os.makedirs(p, exist_ok=True)
        with open(os.path.join(p, "patch.pkg"), "wb") as f:
            f.truncate(patch)
    for label in addons:
        a = os.path.join(root, base, "addcont", tid, label)
        os.makedirs(a, exist_ok=True)
        with open(os.path.join(a, "ac.pkg"), "wb") as f:
            f.truncate(1 << 20)


def sfo(fields):
    """A minimal param.sfo: string (type 2) entries only."""
    import struct
    keys = b"".join(k.encode() + b"\0" for k, _ in fields)
    while len(keys) % 4:
        keys += b"\0"
    vals, entries, koff, voff = b"", b"", 0, 0
    for k, v in fields:
        raw = v.encode() + b"\0"
        size = (len(raw) + 3) & ~3
        entries += struct.pack("<HBBIII", koff, 4, 2, len(raw), size, voff)
        vals += raw.ljust(size, b"\0")
        koff += len(k) + 1
        voff += size
    key_table = 20 + len(entries)
    return struct.pack("<IIIII", 0x46535000, 0x101, key_table, key_table + len(keys), len(fields)) + entries + keys + vals


def main():
    root = os.path.abspath(sys.argv[1])
    for d in ("data/BFpilot", "data/test", "data/pkg", "user", "system_data/priv/appmeta",
              "mnt/usb0/pkg/games", "mnt/usb1", "mnt/ext1/user", "mnt/disc"):
        os.makedirs(os.path.join(root, d), exist_ok=True)
    # Most integration tests exercise controls that a new user opts into.
    if "--all-features" in sys.argv[2:]:
        with open(os.path.join(root, "data/BFpilot/settings.json"), "x") as settings:
            json.dump(dict(packages=True, payloads=True, storage=True, fan=True, copy_mode="both"), settings)
    # Installed titles on internal storage and the M.2 drive.
    installed(root, "user", "PPSA00001", "Fixture Racer", "01.000.000", 64 << 20,
              patch=8 << 20, addons=("SKINPACK0001", "MAPPACK00002"))
    installed(root, "user", "PPSA00002", "Fixture Puzzle", "02.010.000", 16 << 20)
    installed(root, "mnt/ext1/user", "PPSA00003", "Fixture Shooter", "01.005.000", 32 << 20)
    # A homebrew tile: metadata only inside the app folder (as on real consoles).
    hb = os.path.join(root, "user/app/HBRW00001/sce_sys")
    os.makedirs(hb, exist_ok=True)
    with open(os.path.join(hb, "param.json"), "w") as f:
        json.dump({"titleId": "HBRW00001", "contentVersion": "01.000.000",
                   "localizedParameters": {"defaultLanguage": "en-US",
                                           "en-US": {"titleName": "Fixture Homebrew"}}}, f)
    with open(os.path.join(hb, "icon0.png"), "wb") as f:
        f.write(png((200, 60, 60)))
    # A PS4 title: param.sfo in the system appmeta copy, icon in /user/appmeta.
    os.makedirs(os.path.join(root, "user/app/CUSA00001"), exist_ok=True)
    os.makedirs(os.path.join(root, "system_data/priv/appmeta/CUSA00001"), exist_ok=True)
    with open(os.path.join(root, "system_data/priv/appmeta/CUSA00001/param.sfo"), "wb") as f:
        f.write(sfo([("APP_VER", "01.05"), ("CATEGORY", "gd"), ("TITLE", "Fixture PS4 Game"), ("TITLE_ID", "CUSA00001")]))
    os.makedirs(os.path.join(root, "user/appmeta/CUSA00001"), exist_ok=True)
    with open(os.path.join(root, "user/appmeta/CUSA00001/icon0.png"), "wb") as f:
        f.write(png((60, 200, 60)))
    # Packages on USB: older, same, newer, not installed; and a nested one.
    make_pkg(f"{root}/mnt/usb0/Fixture Racer v0.9.pkg", "UP0000-PPSA00001_00-FIXTURE000000001",
             "Fixture Racer", "00.900.000")
    make_pkg(f"{root}/mnt/usb0/pkg/Fixture Puzzle.pkg", "UP0000-PPSA00002_00-FIXTURE000000001",
             "Fixture Puzzle", "02.010.000")
    make_pkg(f"{root}/mnt/usb0/pkg/games/Fixture Shooter 1.10.pkg",
             "UP0000-PPSA00003_00-FIXTURE000000001", "Fixture Shooter", "01.100.000")
    make_pkg(f"{root}/mnt/usb0/pkg/games/Fixture New Game.pkg",
             "UP0000-PPSA00009_00-FIXTURE000000001", "Fixture New Game", "01.000.000", pad=4 << 20)
    make_pkg(f"{root}/data/pkg/Fixture Data Game.pkg", "UP0000-PPSA00010_00-FIXTURE000000001",
             "Fixture Data Game", "01.000.000")
    # A deep package beyond the depth-5 limit must not be listed.
    make_pkg(f"{root}/mnt/usb0/pkg/a/b/c/d/e/f/Too Deep.pkg", "UP0000-PPSA00011_00-FIXTURE000000001",
             "Too Deep", "01.000.000")
    # Payload files for the import/launch flows (not real ELFs; host launch is faked).
    os.makedirs(f"{root}/data/test/payload-src", exist_ok=True)
    for name in ("hello.elf", "tool.bin", "script.js", "receipt.elf"):
        with open(f"{root}/data/test/payload-src/{name}", "wb") as f:
            f.write(b"\x7fELF" + name.encode() + b"\x00" * 64)
    with open(f"{root}/data/test/payload-src/notes.txt", "w") as f:
        f.write("not a payload\n")
    # Some big files for the Storage "largest" view.
    os.makedirs(f"{root}/data/test/big/videos", exist_ok=True)
    for i, mb in enumerate((300, 120, 50)):
        with open(f"{root}/data/test/big/videos/clip{i}.mp4", "wb") as f:
            f.truncate(mb << 20)
    print(root)


if __name__ == "__main__":
    main()
