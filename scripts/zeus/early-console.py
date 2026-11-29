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
            "MOV64\tx0, (0xb8000000 + 2400 * 5760)",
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

# 4 -- two framebuffer probes inside the MMU bring-up.
#      Everything before common_start is register-only, so the kernel can only
#      die at a memory access: the page-table writes, the `bl` calls that need
#      the stack, or the first access after the MMU is on.  These two blocks
#      need no stack, no page tables and no calls; they clobber x4-x7 only.
if "ZEUS_BAND" not in (xnu / "osfmk/arm64/start.s").read_text():
    macro = (
        "#if defined(NEGRONI)\n"
        "/*\n"
        " * zeus probe: paint a white block straight into the framebuffer at a\n"
        " * fixed row, one x offset per probe site.  No stack, no page tables.\n"
        " */\n"
        ".macro ZEUS_BAND idx\n"
        "\tMOV64\tx7, (0xb8000000 + 2500 * 5760 + ((\\idx) * 200))\n"
        "\tmov\tw6, #-1\n"
        "\tmov\tx5, #8\n"
        ".Lzb_row\\@:\n"
        "\tmov\tw4, #32\n"
        ".Lzb_pix\\@:\n"
        "\tstr\tw6, [x7], #4\n"
        "\tsubs\tw4, w4, #1\n"
        "\tb.ne\t.Lzb_pix\\@\n"
        "\tMOV64\tx4, (5760 - 128)\n"
        "\tadd\tx7, x7, x4\n"
        "\tsubs\tx5, x5, #1\n"
        "\tb.ne\t.Lzb_row\\@\n"
        "\tdsb\tsy\n"
        ".endm\n"
        "#endif\n\n"
    )
    edit(
        "osfmk/arm64/start.s",
        [
            (
                "probe macro",
                ".align 2\n\t.globl EXT(start_first_cpu)\n",
                macro + ".align 2\n\t.globl EXT(start_first_cpu)\n",
            ),
            ("probe at common_start", "\ncommon_start:\n", "\ncommon_start:\n\tZEUS_BAND 1\n"),
            (
                "probe at very first instruction",
                "\t.globl EXT(start_first_cpu)\nLEXT(start_first_cpu)\n\n\t// Unlock the core for debugging\n",
                "\t.globl EXT(start_first_cpu)\nLEXT(start_first_cpu)\n\tZEUS_BAND 5\n\n\t// Unlock the core for debugging\n",
            ),
            (
                "probe after stage0 band",
                "\tb.ne\tLnegroni_mark_row\n\tdsb\t\tsy\n#endif\n",
                "\tb.ne\tLnegroni_mark_row\n\tdsb\t\tsy\n\tZEUS_BAND 0\n#endif\n",
            ),
            (
                "probe before MMU on",
                "\tMOV64   x0, SCTLR_EL1_DEFAULT\n",
                "\tZEUS_BAND 2\n\tMOV64   x0, SCTLR_EL1_DEFAULT\n",
            ),
            (
                "probe after MMU on",
                "\tMSR_SCTLR_EL1_X0\n\tisb\t\tsy\n",
                "\tMSR_SCTLR_EL1_X0\n\tisb\t\tsy\n\tZEUS_BAND 3\n",
            ),
        ],
    )
else:
    report.append("start.s probes: already")

# 5 -- the splash-framebuffer block write hardcodes the page holding the V=P L2
#      table as `bootstrap_pagetables + 2*PGBYTES`.  That is only true when the
#      kernel's L1 index is 0, i.e. when bring-up RAM sits in the first gigabyte
#      window the tables cover.  On zeus the window lands at 0x840000000
#      (L1 index 33), so the L2 pages are allocated in a different order and
#      this store can land on the real V=P or KVA table -- which would explain
#      a fault exactly at the moment the MMU is enabled.
edit(
    "osfmk/arm64/start.s",
    [
        (
            "splash fb block write",
            "\tstr\t\tx11, [x13, x12, lsl #TTE_SHIFT]\n#endif\n",
            "\t/*\n"
            "\t * zeus: this store assumes the V=P L2 page sits at\n"
            "\t * bootstrap_pagetables + 2*PGBYTES, which only holds when the\n"
            "\t * kernel's L1 index is 0.  Our window is at L1 index 33, so the\n"
            "\t * page order differs and this would corrupt a live table.\n"
            "\t * The framebuffer is mapped later by arm_vm_init anyway.\n"
            "\t */\n"
            "#endif\n",
        ),
    ],
)

# 6 -- the GitHub macOS runner's KDK ships libTightbeam.a with x86_64 and
#      arm64e slices only, so building DEVELOPMENT for plain arm64 leaves
#      _tb_transport_startup undefined and the link fails.  Exclaves are not
#      used during bring-up; a stub is enough and keeps us independent of the
#      runner image's KDK contents.
edit(
    "osfmk/arm64/negroni_early.c",
    [
        (
            "tightbeam stub",
            "#endif /* NEGRONI */",
            "/*\n"
            " * zeus: the KDK's libTightbeam.a has no plain arm64 slice, so the\n"
            " * link leaves _tb_transport_startup undefined.  Exclaves are not\n"
            " * used during bring-up; the stub keeps the build working.\n"
            " */\n"
            "void tb_transport_startup(void) { }\n\n"
            "#endif /* NEGRONI */",
        ),
    ],
)


# 7 -- force-loading the KDK's libTightbeam.a breaks a plain arm64 build: the
#      runner's KDK carries only x86_64/arm64e slices, and its .exports file
#      then makes kextsymboltool reject the link ("exported name not in import
#      list").  Keep XNU_CONFIG_TIGHTBEAM at 0; osfmk/kern/exclaves.c still
#      references tb_transport_startup, which edit 6 stubs out.
edit(
    "makedefs/MakeInc.def",
    [
        (
            "tightbeam config",
            "ifneq ($(wildcard $(SDKROOT)/usr/local/lib/kernel/platform/libTightbeam.a),)\n"
            "XNU_CONFIG_TIGHTBEAM := 1\n"
            "TIGHTBEAM_IN_SDK := 1\n"
            "else ifneq ($(wildcard $(KDKROOT)/usr/local/lib/kernel/platform/libTightbeam.a),)\n"
            "XNU_CONFIG_TIGHTBEAM := 1\n"
            "endif\n",
            "#\n"
            "# zeus: the KDK ships libTightbeam.a without a plain arm64 slice.\n"
            "# Force-loading it fails the link, and its .exports file then makes\n"
            "# kextsymboltool reject the result.  Keep it out of the build; the\n"
            "# one reference (tb_transport_startup) is stubbed in negroni_early.c.\n"
            "#\n"
            "XNU_CONFIG_TIGHTBEAM := 0\n",
        ),
    ],
)

print("zeus customisation: " + "; ".join(report))