#!/usr/bin/env python3
"""Scan every dtbo overlay for a needle and print matching node paths."""
import sys

sys.path.insert(0, "E:/zeus-ios/scripts")
from importlib import import_module

m = import_module("parse-dtbo".replace("-", "_")) if False else None

import struct
import zlib

DTBO_MAGIC = 0xD7B7AB1E
FDT_MAGIC = 0xD00DFEED


def dtbo_entries(blob):
    for end in ("<", ">"):
        if struct.unpack_from(end + "I", blob, 0)[0] == DTBO_MAGIC:
            order = end
            break
    total_size, header_size, entry_size, count, off, page, ver = struct.unpack_from(
        order + "7I", blob, 4)
    return [dict(index=i,
                 size=struct.unpack_from(order + "I", blob, off + i * entry_size)[0],
                 offset=struct.unpack_from(order + "I", blob, off + i * entry_size + 4)[0])
            for i in range(count)]


def walk(blob):
    (magic, totalsize, off_struct, off_strings, off_rsvmap, version,
     last_comp, boot_cpuid, size_strings, size_struct) = struct.unpack_from(">10I", blob, 0)
    assert magic == FDT_MAGIC

    def s(off):
        e = blob.index(b"\0", off_strings + off)
        return blob[off_strings + off:e].decode("utf-8", "replace")

    p = off_struct
    path, props = [], {}
    while True:
        tag = struct.unpack_from(">I", blob, p)[0]
        p += 4
        if tag == 1:
            e = blob.index(b"\0", p)
            path.append(blob[p:e].decode("utf-8", "replace"))
            p = (e + 1 + 3) & ~3
            props = {}
        elif tag == 2:
            yield "/" + "/".join(x for x in path if x), props
            path.pop()
            props = {}
        elif tag == 3:
            ln, no = struct.unpack_from(">II", blob, p)
            p += 8
            props[s(no)] = blob[p:p + ln]
            p = (p + ln + 3) & ~3
        elif tag == 4:
            continue
        elif tag == 9:
            return


def inflate(d):
    return zlib.decompress(d, 16 + zlib.MAX_WBITS) if d[:2] == b"\x1f\x8b" else d


blob = open(sys.argv[1], "rb").read()
needle = sys.argv[2].lower().encode()
ents = dtbo_entries(blob)
for e in ents:
    raw = inflate(blob[e["offset"]:e["offset"] + e["size"]])
    hits = []
    for p, pr in walk(raw):
        hay = (" ".join([p] + list(pr.keys())).encode() + b" "
               + b" ".join(pr.values())).lower()
        if needle in hay:
            hits.append(p)
    if hits:
        print("[%02d] %d hit(s): %s" % (e["index"], len(hits), ", ".join(hits[:6])))
