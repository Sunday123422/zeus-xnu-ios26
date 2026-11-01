#!/usr/bin/env python3
"""Dump nodes from a specific dtbo overlay entry.

usage: dump-dtbo-node.py <dtbo.img> <entry-index> [substring] [--tree]
"""
import struct
import sys
import zlib

DTBO_MAGIC = 0xD7B7AB1E
FDT_MAGIC = 0xD00DFEED


def dtbo_entries(blob):
    for end in ("<", ">"):
        if struct.unpack_from(end + "I", blob, 0)[0] == DTBO_MAGIC:
            order = end
            break
    _, header_size, entry_size, count, off, page, ver = struct.unpack_from(order + "7I", blob, 4)
    return [dict(size=struct.unpack_from(order + "I", blob, off + i * entry_size)[0],
                 offset=struct.unpack_from(order + "I", blob, off + i * entry_size + 4)[0])
            for i in range(count)]


def walk(blob):
    (magic, _tot, off_struct, off_strings, _rsv, _ver,
     _lc, _bc, _ss, _st) = struct.unpack_from(">10I", blob, 0)
    assert magic == FDT_MAGIC, "bad FDT magic"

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


def render(val):
    if val and val[-1] == 0 and all(32 <= c < 127 or c == 0 for c in val):
        parts = [x for x in val.rstrip(b"\0").split(b"\0")]
        try:
            return " ".join('"%s"' % x.decode() for x in parts if x)
        except UnicodeDecodeError:
            pass
    if val and len(val) % 4 == 0:
        be = struct.unpack(">%dI" % (len(val) // 4), val)
        le = struct.unpack("<%dI" % (len(val) // 4), val)
        if all(w < 0x100000 for w in le):
            return "le=%s" % ",".join("0x%x" % w for w in le)
        if all(w < 0x100000 for w in be):
            return "be=%s" % ",".join("0x%x" % w for w in be)
        return "bytes=%s" % val.hex()
    return "bytes=%s" % val.hex()


def main():
    blob = open(sys.argv[1], "rb").read()
    idx = int(sys.argv[2])
    needle = sys.argv[3] if len(sys.argv) > 3 else None
    e = dtbo_entries(blob)[idx]
    raw = blob[e["offset"]:e["offset"] + e["size"]]
    if raw[:2] == b"\x1f\x8b":
        raw = zlib.decompress(raw, 16 + zlib.MAX_WBITS)
    for path, props in walk(raw):
        if needle and needle not in path:
            continue
        print("\n=== %s" % path)
        for k, v in props.items():
            print("  %-34s %s" % (k, render(v)))


if __name__ == "__main__":
    main()
