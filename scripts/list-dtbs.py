#!/usr/bin/env python3
"""List the base DTB variants inside a vendor_boot image and show their root model."""
import struct
import sys

FDT_MAGIC = 0xD00DFEED


def walk(blob):
    (magic, _tot, off_struct, off_strings, _rsv, _ver,
     _lc, _bc, _ss, _st) = struct.unpack_from(">10I", blob, 0)
    if magic != FDT_MAGIC:
        raise ValueError("bad magic")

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


def txt(v):
    return " ".join(x.decode() for x in v.rstrip(b"\0").split(b"\0") if x)


def main():
    d = open(sys.argv[1], "rb").read()
    for n, (off, size) in enumerate(find_fdts(d)):
        blob = d[off:off + size]
        model = compat = ""
        for p, pr in walk(blob):
            if p == "/":
                model = txt(pr.get("model", b""))
                compat = txt(pr.get("compatible", b""))
                break
        print("[%02d] off=0x%08x size=%-7d %-28s | %s" % (n, off, size, model, compat))


if __name__ == "__main__":
    main()
