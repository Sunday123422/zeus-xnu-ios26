#!/usr/bin/env python3
"""Dump nodes from a base DTB inside a vendor_boot image.

usage: dump-fdt.py <vendor_boot.img> <path-substring> [dtb-index]
       dump-fdt.py <vendor_boot.img> --list      same as list-dtbs.py

A vendor_boot image carries several FDT blobs; `--list` prints which is which
so you can pick a dtb-index without guessing.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from fdtlib import Fdt, as_text, find_fdts, fmt


def blobs(data):
    out = []
    for off, size in find_fdts(data):
        try:
            out.append((off, size, Fdt(data[off:off + size])))
        except ValueError:
            continue
    return out


def root_ident(fdt):
    model = compat = ""
    for path, props in fdt.walk():
        if path == "/":
            model = as_text(props.get("model", b""))
            compat = as_text(props.get("compatible", b""))
            break
    return model, compat


def main():
    if len(sys.argv) < 3:
        raise SystemExit("usage: dump-fdt.py <vendor_boot.img> "
                         "<path-substring>|--list [dtb-index]")

    data = open(sys.argv[1], "rb").read()
    found = blobs(data)
    if not found:
        raise SystemExit("no FDT blob found in image")

    if sys.argv[2] == "--list":
        for n, (off, size, fdt) in enumerate(found):
            model, compat = root_ident(fdt)
            print("[%02d] off=0x%08x size=%-7d %-30s | %s"
                  % (n, off, size, model, compat))
        return

    needle = sys.argv[2]
    idx = int(sys.argv[3]) if len(sys.argv) > 3 else 0
    if not 0 <= idx < len(found):
        raise SystemExit("dtb-index %d out of range (0..%d)" % (idx, len(found) - 1))

    _off, _size, fdt = found[idx]
    shown = 0
    for path, props in fdt.walk():
        if needle not in path:
            continue
        shown += 1
        print("\n=== %s" % path)
        for k, v in props.items():
            print("  %-32s %s" % (k, fmt(k, v)))
    if not shown:
        raise SystemExit("no node path contains %r in dtb %d" % (needle, idx))


if __name__ == "__main__":
    main()
