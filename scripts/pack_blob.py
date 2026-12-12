#!/usr/bin/env python3
"""Pack a file for embedding. Written for BFpilot (MIT).

  pack_blob.py lzma IN OUT           "BFLZ" + LZMA (see src/packed_blob.h)
  pack_blob.py page IN OUT.c --path NAME   web page file as gzip in a C module

Both outputs depend only on the input, so builds stay reproducible. Every
result is unpacked again and compared before it is written.
"""
import argparse
import gzip
import lzma
import mimetypes
import struct
from pathlib import Path


def pack_lzma(data):
    if not data:  # PC test builds embed empty placeholders
        return b""
    best = None
    for lc, pb in ((3, 2), (3, 0), (4, 0), (0, 2)):
        filters = [{"id": lzma.FILTER_LZMA1, "preset": 9 | lzma.PRESET_EXTREME,
                    "dict_size": 1 << 22, "lc": lc, "lp": 0, "pb": pb}]
        body = lzma.compress(data, format=lzma.FORMAT_RAW, filters=filters)
        if best is None or len(body) < len(best[1]):
            best = (filters, body, bytes([(pb * 5 + 0) * 9 + lc]) + struct.pack("<I", 1 << 22))
    filters, body, props = best
    assert lzma.decompress(body, format=lzma.FORMAT_RAW, filters=filters) == data
    return b"BFLZ" + props + struct.pack("<Q", len(data)) + body


def page_module(data, name):
    packed = gzip.compress(data, 9, mtime=0)
    assert gzip.decompress(packed) == data
    rows = [", ".join(str(b) for b in packed[i:i + 24]) for i in range(0, len(packed), 24)]
    mime = mimetypes.guess_type(name)[0] or "application/octet-stream"
    if name.endswith(".js"):
        mime = "text/javascript"
    return ("#include \"asset.h\"\n\nstatic const unsigned char data[] = {\n  " + ",\n  ".join(rows) +
            "\n};\n\n__attribute__((constructor)) static void add(void) {\n"
            f"  asset_register(\"/{name}\", data, sizeof(data), {len(data)}, \"{mime}\");\n}}\n")


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("kind", choices=("lzma", "page"))
    p.add_argument("source", type=Path)
    p.add_argument("out", type=Path)
    p.add_argument("--path")
    a = p.parse_args()
    raw = a.source.read_bytes()
    a.out.parent.mkdir(parents=True, exist_ok=True)
    if a.kind == "lzma":
        a.out.write_bytes(pack_lzma(raw))
    else:
        a.out.write_text(page_module(raw, a.path or a.source.name), encoding="ascii", newline="\n")
