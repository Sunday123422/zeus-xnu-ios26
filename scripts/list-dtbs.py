#!/usr/bin/env python3
"""List the base DTB variants inside a vendor_boot image and show their root id.

usage: list-dtbs.py <vendor_boot.img> [compatible-needle]

The board picker matches on `qcom,board-id` / `qcom,msm-id`, so those are
printed too -- `model` alone cannot tell the waipio variants apart, they all
say "Qualcomm Technologies, Inc. Waipio".
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from fdtlib import Fdt, as_cells, as_text, find_fdts, fmt

INTEREST = ("qcom,board-id", "qcom,msm-id", "model", "compatible")


def root_props(fdt):
    for path, props in fdt.walk():
        if path == "/":
            return props
    return {}


def cell_pairs(val):
    """qcom,msm-id / qcom,board-id packs (soc, rev) or (soc, rev, variant, sub)."""
    cells = as_cells(val)
    if not cells:
        return ""
    return ",".join("0x%x" % c for c in cells)


def main():
    if len(sys.argv) < 2:
        raise SystemExit("usage: list-dtbs.py <vendor_boot.img> [compatible-needle]")

    data = open(sys.argv[1], "rb").read()
    needle = sys.argv[2].lower() if len(sys.argv) > 2 else None

    n_ok = 0
    for n, (off, size) in enumerate(find_fdts(data)):
        try:
            fdt = Fdt(data[off:off + size])
        except ValueError as exc:
            print("[%02d] off=0x%08x size=%-7d <unparsable: %s>" % (n, off, size, exc))
            continue

        props = root_props(fdt)
        model = as_text(props.get("model", b""))
        compat = as_text(props.get("compatible", b""))
        if needle and needle not in (model + " " + compat).lower():
            continue

        n_ok += 1
        print("[%02d] off=0x%08x size=%-7d %s" % (n, off, size, model))
        print("     compatible : %s" % compat)
        for key in ("qcom,msm-id", "qcom,board-id"):
            if key in props:
                print("     %-11s: %s" % (key, cell_pairs(props[key])))
        nodes = sum(1 for _ in fdt.walk())
        print("     nodes      : %d" % nodes)
    if not n_ok:
        raise SystemExit("no DTB matched %r" % needle if needle else "no DTB found")


if __name__ == "__main__":
    main()
