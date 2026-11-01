#!/usr/bin/env python3
"""Cross-check the MMIO bases our drivers hardcode against the device tree.

Every physical address in zeus_touch / the display and GPU glue was transcribed
by hand from dmesg, /proc/iomem or a reference implementation. Hand-transcribed
addresses are exactly the kind of thing that is silently one hex digit off, so
this script verifies each one against a node that actually exists in the DTB:

  * FOUND      -- some /soc node's reg range contains the base
  * RESERVED   -- base falls inside a reserved-memory carveout (never MMIO)
  * UNKNOWN    -- no node claims it; the constant is probably wrong

usage: check-mmio.py <vendor_boot.img> [dtb-index]
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from fdtlib import Fdt, as_text, find_fdts, reg_names, reg_pairs

# (label, base, size, expected dtb node-name substring or None)
CLAIMS = [
    ("TLMM",            0x0F100000, 0x2000,   "pinctrl@f000000"),
    ("SPI SE4 (touch)", 0x00990000, 0x4000,   "990000"),
    ("GPU kgsl-3d0",    0x03D00000, 0x10000,  "kgsl-3d0"),
    ("MDP",             0x0AE00000, 0x1000,   "mdss_mdp"),
    ("DSI0 ctrl",       0x0AE94000, 0x400,    "mdss_dsi_ctrl0"),
    ("DSI0 phy",        0x0AE94400, 0xA00,    "mdss_dsi_phy0"),
    ("DSI0 pll_base",   0x0AE94900, 0x400,    "mdss_dsi_phy0"),
    ("PCIe0 parf",      0x01C00000, 0x3000,   "pcie@1c00000"),
    ("PCIe0 phy",       0x01C06000, 0x2000,   "pcie@1c00000"),
    ("PCIe0 dm_core",   0x60000000, 0xF1D,    "pcie@1c00000"),
    ("CNSS IPA iova",   0xB0000000, 0x10000,  "cnss-qca6490"),
    ("BT UART (SE20)",  0x00894000, 0x4000,   "qup_uart@894000"),
    ("Console (SE7)",   0x0099C000, 0x4000,   "qup_uart@99c000"),
    ("QUPV3_0 SE",      0x009C0000, 0x2000,   "qupv3_0_geni_se"),
    ("QUPV3_1 SE",      0x00AC0000, 0x2000,   "qupv3_1_geni_se"),
    ("QUPV3_2 SE",      0x008C0000, 0x2000,   "qupv3_2_geni_se"),
]

# Carveouts that must never be treated as MMIO or as free RAM.
#
# Deliberately absent: cnss_wlan_region. It is a 32 MiB "reusable, shared-dma-pool"
# with `alloc-ranges = <0 0 0 0xffffffff>`, i.e. the base is chosen at runtime, so
# there is no fixed physical address to assert. And 0xb0000000 -- the cnss node's
# own `reg` -- is an IOMMU/IPA *virtual* window, not physical memory; listing it
# here would be a category error.
RESERVED = [
    ("hyp_region",         0x80000000, 0x00600000),
    ("smem",               0x80900000, 0x00200000),
    ("ipa_fw",             0x8B900000, 0x00010000),
    ("ipa_gsi",            0x8B910000, 0x0000A000),
    ("gpu_micro_code",     0x8B91A000, 0x00002000),
    ("mpss (modem)",       0x8BC00000, 0x13200000),
    ("adsp",               0x9FD00000, 0x03100000),
]


def regions(fdt):
    """Yield (path, base, size, reg_name) for every node with a usable `reg`."""
    for path, props, parent in fdt.walk_nodes():
        names = reg_names(props)
        for n, (base, size) in enumerate(reg_pairs(props, parent)):
            if size:
                yield path, base, size, (names[n] if n < len(names) else "")


def overlaps(a, alen, b, blen):
    return a < b + blen and b < a + alen


def main():
    if len(sys.argv) < 2:
        raise SystemExit("usage: check-mmio.py <vendor_boot.img> [dtb-index]\n"
                         "       check-mmio.py <vendor_boot.img> --range <base> <size>")

    data = open(sys.argv[1], "rb").read()

    # --range mode: answer "is this physical window free?" for a loader that is
    # about to drop something at a hand-picked address (BootShim's FD_BASE).
    if "--range" in sys.argv:
        i = sys.argv.index("--range")
        base = int(sys.argv[i + 1], 0)
        length = int(sys.argv[i + 2], 0)
        print("range 0x%08x..0x%08x (%d bytes)\n" % (base, base + length, length))
        hits = 0
        for n, (off, size) in enumerate(find_fdts(data)):
            try:
                fdt = Fdt(data[off:off + size])
            except ValueError:
                continue
            for path, b, s, rn in regions(fdt):
                if overlaps(base, length, b, s):
                    print("[HIT ] dtb[%02d] %s%s  0x%x+0x%x" %
                          (n, path, (" [%s]" % rn) if rn else "", b, s))
                    hits += 1
            for name, b, s in RESERVED:
                if overlaps(base, length, b, s):
                    print("[HIT ] dtb[%02d] reserved-memory %s  0x%x+0x%x" %
                          (n, name, b, s))
                    hits += 1
            # reserved-memory carveouts straight from the DT (authoritative --
            # the hardcoded RESERVED list is only a convenience subset).
            for path, props, parent in fdt.walk_nodes():
                if not path.startswith("/reserved-memory/"):
                    continue
                for b, s in reg_pairs(props, parent):
                    if s and overlaps(base, length, b, s):
                        print("[HIT ] dtb[%02d] %s  0x%x+0x%x" % (n, path, b, s))
                        hits += 1
        print("=> %s" % ("OVERLAPS (%d)" % hits if hits else "free in every DTB checked"))
        return 0 if not hits else 1

    idx = int(sys.argv[2]) if len(sys.argv) > 2 else 11
    spans = find_fdts(data)
    if not 0 <= idx < len(spans):
        raise SystemExit("dtb-index out of range")

    off, size = spans[idx]
    fdt = Fdt(data[off:off + size])
    model = ""
    for p, pr in fdt.walk():
        if p == "/":
            model = as_text(pr.get("model", b""))
            break
    print("DTB [%02d] %s\n" % (idx, model))

    regs = list(regions(fdt))
    bad = 0
    for label, base, length, hint in CLAIMS:
        hit = [(p, b, s, n) for p, b, s, n in regs if overlaps(base, length, b, s)]
        hint_ok = hint is not None and any(hint in p for p, _b, _s, _n in hit)
        res = [(n, b, s) for n, b, s in RESERVED if overlaps(base, length, b, s)]

        if hit:
            # Several nodes can share one SE address (i2c/spi/uart variants of
            # the same QUP). Prefer the one the claim names; fall back to first.
            p, b, s, nm = next((h for h in hit if hint and hint in h[0]), hit[0])
            mark = "ok  " if (hint is None or hint_ok) else "MISM"
            if mark != "ok  ":
                bad += 1
            extra = (" [%s]" % nm) if nm else ""
            shared = ""
            if len(hit) > 1:
                others = [x[0].rsplit("/", 1)[-1] for x in hit if x[0] != p]
                if others:
                    shared = "  (also: %s)" % ", ".join(others)
            print("[%s] %-16s 0x%08x +0x%-6x -> %s%s  (reg 0x%x+0x%x)%s"
                  % (mark, label, base, length, p, extra, b, s, shared))
            if hint and not hint_ok:
                print("        expected a node matching %r, got %s"
                      % (hint, ", ".join(x[0] for x in hit)))
        elif res:
            bad += 1
            print("[BAD ] %-16s 0x%08x +0x%-6x  inside reserved-memory %s -- not MMIO"
                  % (label, base, length, res[0][0]))
        else:
            bad += 1
            print("[????] %-16s 0x%08x +0x%-6x  no DT node claims this range"
                  % (label, base, length))

    print("\n%d claim(s) need attention" % bad)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
