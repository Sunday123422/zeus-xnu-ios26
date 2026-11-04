#!/usr/bin/env python3
"""zeus customisation of the negroni kernel tree.

Three edits, each anchored on exact text so a changed tree fails loudly:

  1. osfmk/arm64/negroni_early.c -- bootstrap console geometry
       negroni is 1080x2412 / stride 1080; zeus is 1440x3200 / stride 1440.
       With the wrong stride every early line lands on the wrong scanline and
       the stage bars smear into a few dashes.

  2. osfmk/arm64/start.s -- the stage-0 white band
       It is painted at `0xb8000000 + 2380 * 4320` (negroni geometry) before
       any stack or page table exists.  Point it at zeus's bottom rows.

  3. osfmk/arm64/arm_vm_init.c -- a mark at function entry
       The series only marks the *end* of arm_vm_init (stages 10-14), so a
       hang inside start.s and a hang inside VM setup look identical.  Stage 4
       here bisects the two.

Idempotent: re-running on an already patched tree is a no-op.
"""

import sys
from pathlib import Path

if len(sys.argv) != 2:
    sys.exit("usage: early-console.py <xnu tree>")

xnu = Path(sys.argv[1])
report = []


def edit(rel, pairs):
    path = xnu / rel
    if not path.is_file():
        sys.exit(f"zeus: {path} missing; is the negroni series applied?")
    text = path.read_text()
    for label, old, new in pairs:
        if new in text:
            report.append(f"{label}: already")
            continue
        if old not in text:
            sys.exit(f"zeus: {rel}: anchor for {label!r} not found")
        text = text.replace(old, new, 1)
        report.append(f"{label}: patched")
    path.write_text(text)


# 1 -- geometry of the bootstrap console
edit(
    "osfmk/arm64/negroni_early.c",
    [
        ("width", "#define EARLY_WIDTH 1080u", "#define EARLY_WIDTH 1440u"),
        ("height", "#define EARLY_HEIGHT 2412u", "#define EARLY_HEIGHT 3200u"),
        ("stride", "#define EARLY_STRIDE (4320u / 4)", "#define EARLY_STRIDE (5760u / 4)"),
    ],
)

# 2 -- stage 0 band, painted straight into the framebuffer with no stack
edit(
    "osfmk/arm64/start.s",
    [
        (
            "stage0 band origin",
            "MOV64\tx0, (0xb8000000 + 2380 * 4320)",
            "MOV64\tx0, (0xb8000000 + 3168 * 5760)",
        ),
        ("stage0 band stride", "\tmov\t\tx4, #4320\n", "\tmov\t\tx4, #5760\n"),
    ],
)

# 3 -- bisect: did we reach VM setup at all?
edit(
    "osfmk/arm64/arm_vm_init.c",
    [
        (
            "arm_vm_init entry mark",
            "\t/*\n\t * Get the virtual and physical kernel-managed memory base from boot_args.\n\t */\n\tgVirtBase = args->virtBase;",
            '\tnegroni_early_mark(4, "arm_vm_init entered");\n\n\t/*\n\t * Get the virtual and physical kernel-managed memory base from boot_args.\n\t */\n\tgVirtBase = args->virtBase;',
        ),
    ],
)

print("zeus customisation: " + "; ".join(report))
