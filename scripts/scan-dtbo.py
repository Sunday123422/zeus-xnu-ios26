#!/usr/bin/env python3
"""Scan every dtbo overlay for a needle and print matching node paths.

    scan-dtbo.py <dtbo.img> <needle> [max-paths]

The needle is matched case-insensitively against the node path, every property
name, and every property value -- so `cnss` finds both `compatible =
"qcom,cnss-qca6490"` and the node whose name contains it.

Rewritten on top of fdtlib: the previous version reset `props` on BEGIN_NODE,
so a container node reported only its last child's leftovers and any needle
living in a container node's own properties was missed.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from fdtlib import Fdt, dtbo_entries, maybe_inflate

SHOW_MAX = 6


def haystack(path, props):
    parts = [path]
    parts.extend(props.keys())
    parts.extend(v.decode("latin-1") for v in props.values())
    return " ".join(parts).lower()


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__.strip().splitlines()[2].strip())

    blob = open(sys.argv[1], "rb").read()
    needle = sys.argv[2].lower()
    show_max = int(sys.argv[3]) if len(sys.argv) > 3 else SHOW_MAX

    found = dtbo_entries(blob)
    if not found:
        raise SystemExit("not a DTBO image")
    entries, version = found

    total = 0
    print("DTBO v%d entries=%d needle=%r" % (version, len(entries), needle))
    for e in entries:
        try:
            fdt = Fdt(maybe_inflate(blob[e["offset"]:e["offset"] + e["size"]]))
            hits = [p for p, pr in fdt.walk() if needle in haystack(p, pr)]
        except Exception as exc:  # noqa: BLE001
            print("  [%02d] <unparsable: %s>" % (e["index"], exc))
            continue
        if not hits:
            continue
        total += len(hits)
        more = "" if len(hits) <= show_max else " ... (+%d)" % (len(hits) - show_max)
        print("  [%02d] %d hit(s): %s%s"
              % (e["index"], len(hits), ", ".join(hits[:show_max]), more))
    print("total %d hit(s)" % total)


if __name__ == "__main__":
    main()
