#!/usr/bin/env python3
"""Dump nodes from a specific dtbo overlay entry.

usage: dump-dtbo-node.py <dtbo.img> <entry-index> [path-substring]

Kept as a thin wrapper around fdtlib so it agrees with parse-dtbo.py. The old
standalone walker dropped container-node properties (`pinctrl@f000000` showed
no `reg`), which is exactly the class of mistake that made me chase a phantom
0x10000 TLMM base offset.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from fdtlib import Fdt, dtbo_entries, fmt, maybe_inflate


def main():
    if len(sys.argv) < 3:
        raise SystemExit("usage: dump-dtbo-node.py <dtbo.img> <entry-index> "
                         "[path-substring]")

    blob = open(sys.argv[1], "rb").read()
    idx = int(sys.argv[2])
    needle = sys.argv[3] if len(sys.argv) > 3 else None

    found = dtbo_entries(blob)
    if not found:
        raise SystemExit("not a DTBO image")
    entries, _version = found
    if not 0 <= idx < len(entries):
        raise SystemExit("entry %d out of range (0..%d)" % (idx, len(entries) - 1))

    e = entries[idx]
    fdt = Fdt(maybe_inflate(blob[e["offset"]:e["offset"] + e["size"]]))
    shown = 0
    for path, props in fdt.walk():
        if needle and needle not in path:
            continue
        shown += 1
        print("\n=== %s" % path)
        for k, v in props.items():
            print("  %-34s %s" % (k, fmt(k, v)))
    if not shown:
        raise SystemExit("no node path contains %r in entry %d" % (needle, idx))


if __name__ == "__main__":
    main()
