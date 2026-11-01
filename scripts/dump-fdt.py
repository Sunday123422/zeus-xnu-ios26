#!/usr/bin/env python3
"""Dump nodes from the first base DTB inside a vendor_boot image.

usage: dump-fdt.py <vendor_boot.img> <path-substring> [dtb-index]
"""
import struct
import sys

FDT_MAGIC = 0xD00DFEED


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


def render(v):
    if v and v[-1] == 0 and all(32 <= c < 127 or c == 0 for c in v):
        parts = [x for x in v.rstrip(b"\0").split(b"\0") if x]
        try:
            return " ".join('"%s"' % x.decode() for x in parts)
        except UnicodeDecodeError:
            pass
    if v and len(v) % 4 == 0:
        be = struct.unpack(">%dI" % (len(v) // 4), v)
        le = struct.unpack("<%dI" % (len(v) // 4), v)
        if all(w < 0x10000000 for w in be):
            return " ".join("0x%x" % w for w in be)
    return v.hex()


def find_fdts(d):
    out, i = [], 0
    while True:
        i = d.find(b"\xd0\x0d\xfe\xed", i)
        if i < 0:
            return out
        tot = struct.unpack_from(">I", d, i + 4)[0]
        if 1024 < tot < 4 * 1024 * 1024 and i + tot <= len(d):
            out.append((i, tot))
        i += 1


def main():
    d = open(sys.argv[1], "rb").read()
    needle = sys.argv[2]
    idx = int(sys.argv[3]) if len(sys.argv) > 3 else 0
    off, size = find_fdts(d)[idx]
    for path, props in walk(d[off:off + size]):
        if needle not in path:
            continue
        print("\n=== %s" % path)
        for k, v in props.items():
            print("  %-32s %s" % (k, render(v)))


if __name__ == "__main__":
    main()
