#!/usr/bin/env python3
"""List the Android DTBO entries in a dtbo image, optionally dumping one.

    parse-dtbo.py <dtbo.img>                    list entries
    parse-dtbo.py <dtbo.img> <entry> [needle]   dump one entry's nodes

Built on fdtlib so container-node properties survive. The first version of this
script kept a single `props` dict and therefore lost every property of a node
that had children -- which is why /soc/pinctrl@f000000 appeared to have no `reg`.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from fdtlib import Fdt, as_cells, as_text, dtbo_entries, fmt, maybe_inflate


def load(blob, entry):
    return Fdt(maybe_inflate(blob[entry["offset"]:entry["offset"] + entry["size"]]))


def root(props):
    """(compatible, msm-id, board-id) for an overlay root."""
    return (as_text(props.get("compatible", b"")),
            as_cells(props.get("qcom,msm-id", b"")),
            as_cells(props.get("qcom,board-id", b"")))


def cells(v):
    return ",".join("0x%x" % c for c in v) if v else "-"


def main():
    blob = open(sys.argv[1], "rb").read()
    found = dtbo_entries(blob)
    if not found:
        raise SystemExit("not a DTBO image")
    entries, version = found

    if len(sys.argv) <= 2:
        # msm-id/board-id decide which overlay the bootloader actually applies;
        # `compatible` alone is ambiguous because several waipio boards share it.
        print("DTBO v%d entries=%d" % (version, len(entries)))
        for e in entries:
            try:
                fdt = load(blob, e)
                nodes = sum(1 for _ in fdt.walk())
                compat, msm, board = "", None, None
                for p, pr in fdt.walk():
                    if p == "/":
                        compat, msm, board = root(pr)
                        break
                print("  [%02d] size=%-8d nodes=%-5d msm=%-12s board=%-12s %s"
                      % (e["index"], e["size"], nodes, cells(msm), cells(board), compat))
            except Exception as exc:  # noqa: BLE001
                print("  [%02d] size=%-8d <unparsable: %s>" % (e["index"], e["size"], exc))
        return

    idx = int(sys.argv[2])
    needle = sys.argv[3] if len(sys.argv) > 3 else None
    for node, props in load(blob, entries[idx]).walk():
        if needle and needle not in node:
            continue
        print("\n=== %s" % node)
        for k, v in props.items():
            print("  %-34s %s" % (k, fmt(k, v)))


if __name__ == "__main__":
    main()
