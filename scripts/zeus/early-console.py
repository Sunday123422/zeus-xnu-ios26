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

# 1b -- export the (possibly relocated) framebuffer pointer: the watchdog
#       petter draws a heartbeat into the bottom strip the console never
#       touches, and it must use arm_vm_init's relocated VA, not 0xb8000000.
edit(
    "osfmk/arm64/negroni_early.c",
    [
        (
            "fb pointer export",
            'static volatile uint32_t *early_fb = (volatile uint32_t *)(uintptr_t)0xb8000000;   /* Mu GOP framebuffer ("Display Reserved") */\n',
            'static volatile uint32_t *early_fb = (volatile uint32_t *)(uintptr_t)0xb8000000;   /* Mu GOP framebuffer ("Display Reserved") */\n'
            "\n"
            "/* zeus: the watchdog petter draws its heartbeat through this, so\n"
            " * the relocation done by negroni_early_relocate() is honoured. */\n"
            "volatile uint32_t *\n"
            "negroni_early_fb(void)\n"
            "{\n"
            "\treturn early_fb;\n"
            "}\n",
        ),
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
        "/*\n"
        " * zeus mark: like ZEUS_BAND but with an explicit row and x offset, for\n"
        " * probes whose index does not fit the 200-px grid.  Clobbers x4-x7.\n"
        " */\n"
        ".macro ZEUS_MARK row, xoff\n"
        "\tMOV64\tx7, (0xb8000000 + (\\row) * 5760 + (\\xoff))\n"
        "\tmov\tw6, #-1\n"
        "\tmov\tx5, #8\n"
        ".Lzm_row\\@:\n"
        "\tmov\tw4, #32\n"
        ".Lzm_pix\\@:\n"
        "\tstr\tw6, [x7], #4\n"
        "\tsubs\tw4, w4, #1\n"
        "\tb.ne\t.Lzm_pix\\@\n"
        "\tMOV64\tx4, (5760 - 128)\n"
        "\tadd\tx7, x7, x4\n"
        "\tsubs\tx5, x5, #1\n"
        "\tb.ne\t.Lzm_row\\@\n"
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

# 5 -- KEEP the splash-framebuffer block write (2026-11-29 correction).
#
# The earlier version of this script deleted the negroni FB block store because
# "the window lands at L1 index 33 on zeus".  That index was computed with 4K
# page assumptions; the kernel uses 16K pages, where the L1 index of BOTH the
# window (0x841004000) and the framebuffer (0xB8000000) is 0 -- the same
# geometry as the proven-good negroni port.  Deleting the store left the
# framebuffer unmapped when the MMU comes on, and the kernel died exactly at
# ZEUS_BAND 3, the first framebuffer access after SCTLR_EL1.M=1 (white bands
# 0/1/2 and the stage0 block did paint; band 3 never did, boot photo
# 2026-11-29 23:5x).  zeus needs this store exactly like negroni does.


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

# 8 -- register the kernel PRNG without the corecrypto kext (port of slop
#      0013/0014 to 12377; the series skips them as incompatible).  On Apple,
#      the corecrypto kext calls register_and_init_prng(); this port has no
#      such kext, so prng_ctx/prng_funcs stay NULL and the first read_random()
#      (commpage_populate during vm_commpage_init) takes a NULL function
#      pointer: pc=0 instruction abort, 2026-11-30.  The built-in HMAC-SHA256
#      DRBG (the same one early_random uses) is registered instead, from
#      STARTUP(EARLY_BOOT) which runs before vm_commpage_init.
#
#      The same startup also installs the crypto KPI table (g_crypto_funcs),
#      the second half of the kext-less story: vm_map_store_crypto_init
#      (STARTUP EARLY_BOOT) dispatches crypto_random_kmem_ctx_size through
#      it and data-aborts on the NULL table (pc 0x7ba37d4, ESR 0x96000005).
#      Patching libkern/crypto/corecrypto_rand.c does NOT work: the KDK
#      archive provides that object and the linker never pulls our
#      recompiled copy, so the registration happens here instead.  Only the
#      RNG members are filled; other crypto KPI members stay NULL until a
#      real crypto port lands.
NEGRONI_PRNG = r"""#if defined(NEGRONI)
/*
 * The corecrypto kext normally installs the kernel PRNG. NEGRONI has no such
 * kext: use the built-in HMAC-SHA256 DRBG, just as early_random does. A
 * single mutex serializes generation and reseeding across all CPUs. This
 * favors a small, auditable bring-up implementation over per-CPU scaling.
 * This registers the PRNG and the RNG members of the crypto KPI table.
 */
#include <kern/startup.h>
#include <kern/thread.h>
#include <libkern/crypto/register_crypto.h>

extern void IOSleep(int);

extern void read_random(void *buffer, unsigned int numBytes);

static LCK_GRP_DECLARE(negroni_prng_group, "negroni-prng");
static LCK_MTX_DECLARE(negroni_prng_lock, &negroni_prng_group);
static struct cckprng_ctx negroni_prng_ctx;
static const struct ccdrbg_nisthmac_custom negroni_prng_custom = {
	.di = &ccsha256_ltc_di,
	.strictFIPS = 0,
};
static cckprng_getentropy negroni_getentropy;
static void *negroni_getentropy_arg;
static unsigned negroni_max_ngens;
static bool negroni_generators[MAX_CPUS];

static struct ccdrbg_state *
negroni_prng_state(struct cckprng_ctx *ctx)
{
	return (struct ccdrbg_state *)ctx->drbg_state;
}

static void
negroni_prng_check(int status)
{
	if (status != CCDRBG_STATUS_OK) {
		panic("NEGRONI HMAC DRBG error %d", status);
	}
}

static void
negroni_prng_init_with_getentropy(struct cckprng_ctx *ctx, unsigned max_ngens,
    size_t seed_nbytes, const void *seed, size_t nonce_nbytes, const void *nonce,
    cckprng_getentropy getentropy, void *getentropy_arg)
{
	assert(max_ngens > 0 && max_ngens <= MAX_CPUS);
	ccdrbg_factory_nisthmac(&ctx->drbg_info, &negroni_prng_custom);
	assert(ctx->drbg_info.size <= sizeof(ctx->drbg_state));
	const char ps[] = "xnu negroni kernel random";
	negroni_prng_check(ccdrbg_init(&ctx->drbg_info, negroni_prng_state(ctx),
	    seed_nbytes, seed, nonce_nbytes, nonce, sizeof(ps) - 1, ps));
	negroni_getentropy = getentropy;
	negroni_getentropy_arg = getentropy_arg;
	negroni_max_ngens = max_ngens;
}

static void
negroni_prng_init(struct cckprng_ctx *ctx, size_t seed_nbytes, const void *seed,
    size_t nonce_nbytes, const void *nonce, cckprng_getentropy getentropy,
    void *getentropy_arg)
{
	negroni_prng_init_with_getentropy(ctx, MAX_CPUS, seed_nbytes, seed,
	    nonce_nbytes, nonce, getentropy, getentropy_arg);
}

static void
negroni_prng_initgen(__unused struct cckprng_ctx *ctx, unsigned gen_idx)
{
	lck_mtx_lock(&negroni_prng_lock);
	assert(gen_idx < negroni_max_ngens);
	assert(!negroni_generators[gen_idx]);
	negroni_generators[gen_idx] = true;
	lck_mtx_unlock(&negroni_prng_lock);
}

static void
negroni_prng_reseed(struct cckprng_ctx *ctx, size_t nbytes, const void *seed)
{
	lck_mtx_lock(&negroni_prng_lock);
	negroni_prng_check(ccdrbg_reseed(&ctx->drbg_info, negroni_prng_state(ctx),
	    nbytes, seed, 0, NULL));
	lck_mtx_unlock(&negroni_prng_lock);
}

static void
negroni_prng_refresh(struct cckprng_ctx *ctx)
{
	/* The entropy callback also uses try-lock; refresh must not wait. */
	if (!lck_mtx_try_lock(&negroni_prng_lock)) {
		return;
	}
	uint8_t entropy[CCKPRNG_ENTROPY_SIZE];
	size_t nbytes = sizeof(entropy);
	int32_t nsamples = negroni_getentropy(&nbytes, entropy, negroni_getentropy_arg);
	if (nsamples < 0) {
		panic("NEGRONI PRNG entropy health test failed");
	}
	if (nsamples >= 256) {
		assert(nbytes >= SEED_SIZE && nbytes <= sizeof(entropy));
		negroni_prng_check(ccdrbg_reseed(&ctx->drbg_info, negroni_prng_state(ctx),
		    nbytes, entropy, 0, NULL));
	}
	cc_clear(sizeof(entropy), entropy);
	lck_mtx_unlock(&negroni_prng_lock);
}

static void
negroni_prng_generate(struct cckprng_ctx *ctx, unsigned gen_idx,
    size_t nbytes, void *out)
{
	assert(nbytes <= CCKPRNG_GENERATE_MAX_NBYTES);
	lck_mtx_lock(&negroni_prng_lock);
	assert(gen_idx < negroni_max_ngens && negroni_generators[gen_idx]);
	negroni_prng_check(ccdrbg_generate(&ctx->drbg_info, negroni_prng_state(ctx),
	    nbytes, out, 0, NULL));
	lck_mtx_unlock(&negroni_prng_lock);
}

/* Crypto KPI RNG members: the corecrypto kext installs this table on Apple
 * hardware; without it the crypto_random_* wrappers dereference NULL.  The
 * PRNG is global, so the per-context state is unused. */
static void
negroni_crypto_random_generate(__unused crypto_random_ctx_t ctx, void *random,
    size_t random_size)
{
	read_random(random, (unsigned int)random_size);
}

static void
negroni_crypto_random_uniform(__unused crypto_random_ctx_t ctx, uint64_t bound,
    uint64_t *random)
{
	uint64_t v, limit;

	if (bound <= 1) {
		*random = 0;
		return;
	}
	limit = UINT64_MAX - (UINT64_MAX % bound);
	do {
		read_random(&v, sizeof(v));
	} while (v >= limit);
	*random = v % bound;
}

static size_t
negroni_crypto_random_kmem_ctx_size(void)
{
	return sizeof(uint64_t);
}

static void
negroni_crypto_random_kmem_init(__unused crypto_random_ctx_t ctx)
{
}

static struct ccrng_state *
negroni_ccrng_fn(__unused int *error)
{
	return NULL;
}

static struct crypto_functions negroni_crypto_functions = {
	.ccrng_fn = negroni_ccrng_fn,
	.random_generate_fn = negroni_crypto_random_generate,
	.random_uniform_fn = negroni_crypto_random_uniform,
	.random_kmem_ctx_size_fn = negroni_crypto_random_kmem_ctx_size,
	.random_kmem_init_fn = negroni_crypto_random_kmem_init,
};

__startup_func
static void
negroni_prng_startup(void)
{
	/* Ensure the boot seed exists before registration erases the early DRBG. */
	(void)early_random();
	const struct cckprng_funcs funcs = {
		.init = negroni_prng_init,
		.initgen = negroni_prng_initgen,
		.reseed = negroni_prng_reseed,
		.refresh = negroni_prng_refresh,
		.generate = negroni_prng_generate,
		.init_with_getentropy = negroni_prng_init_with_getentropy,
	};
	register_and_init_prng(&negroni_prng_ctx, &funcs);
	(void)register_crypto_functions(&negroni_crypto_functions);
	kprintf("NEGRONI PRNG: HMAC-SHA256 registered\n");
}
STARTUP(EARLY_BOOT, STARTUP_RANK_FIRST, negroni_prng_startup);
#endif /* NEGRONI */

"""
edit(
    "osfmk/prng/prng_random.c",
    [
        (
            "negroni prng registration",
            "} erandom = {.drbg_custom = {\n"
            "\t\t     .di         = &ccsha256_ltc_di,\n"
            "\t\t     .strictFIPS = 0,\n"
            "\t     }};\n",
            "} erandom = {.drbg_custom = {\n"
            "\t\t     .di         = &ccsha256_ltc_di,\n"
            "\t\t     .strictFIPS = 0,\n"
            "\t     }};\n\n" + NEGRONI_PRNG,
        ),
    ],
)

# 10 -- the undefined-instruction panic prints only pc/instr.  When a valid
#       A64 word is reported undefined, the CPU is almost certainly in AArch32
#       (nRW=0) or Illegal (IL=1) state after a bad exception return; the saved
#       CPSR decides it.  Print cpsr/sp/lr/x8 with the panic.
edit(
    "osfmk/arm64/sleh.c",
    [
        (
            "undef panic context",
            '\t\t\tpanic("Undefined kernel instruction: pc=%p instr=%x", (void*)get_saved_state_pc(state), instr);',
            '\t\t\tpanic("Undefined kernel instruction: pc=%p instr=%x cpsr=%x sp=%p lr=%p x8=%p",\n'
            '\t\t\t    (void*)get_saved_state_pc(state), instr,\n'
            '\t\t\t    (unsigned int)get_saved_state_cpsr(state),\n'
            '\t\t\t    (void*)get_saved_state_sp(state),\n'
            '\t\t\t    (void*)get_saved_state_lr(state),\n'
            '\t\t\t    (void*)get_saved_state_reg(state, 8));',
        ),
    ],
)

# 11 -- the OEM firmware arms the Gunyah VM watchdog for this VM: Android's
#       gh_virt_wdt pets it through SMC, and without a pet the VM resets ~23 s
#       after power-on whatever the kernel is doing (2026-12-01 boots died at
#       uptime ~20.7 s with no panic).  Raise the bite time in the first
#       instructions of start_first_cpu so the kernel gets room, using the same
#       SMC ids as the uke UniXNU port: 0x86000008 = set time (x1 bark, 0xffff =
#       unchanged; x2 bite ms), 0x86000007 = pet.
edit(
    "osfmk/arm64/start.s",
    [
        (
            "gunyah wdt raise at entry",
            "\t.globl EXT(start_first_cpu)\nLEXT(start_first_cpu)\n\tZEUS_BAND 5\n\n\t// Unlock the core for debugging\n",
            "\t.globl EXT(start_first_cpu)\nLEXT(start_first_cpu)\n"
            "#if defined(NEGRONI)\n"
            "\t/* Gunyah virtual watchdog, per gh_virt_wdt.c: SMC 0x86000008\n"
            "\t * SET_TIME takes x1 = bark ms and x2 = bite ms, both u16\n"
            "\t * (0xffff would mean \"leave unchanged\"); SMC 0x86000007 pets;\n"
            "\t * SMC 0x86000005 CONTROL(3) takes the watchdog over.  This build\n"
            "\t * is the decisive probe: bark 4 s / bite 5 s.  If the SMC has\n"
            "\t * any effect the VM resets ~5 s after the kernel starts; if the\n"
            "\t * petter also works it never resets.  A reset at the usual\n"
            "\t * ~23 s means the call is silently ignored.  x0 (boot args) is\n"
            "\t * kept in x20, proven preserved across this call; x19 is\n"
            "\t * avoided (that boot never reached the console).  The marks\n"
            "\t * make the call outcome visible without a serial port:\n"
            "\t *   row 2520 x0    reached start_first_cpu\n"
            "\t *   row 2520 x200  the SMC returned\n"
            "\t *   row 2520 x400  return value 0 (time accepted)\n"
            "\t *   row 2520 x600  return value != 0 (rejected) */\n"
            "\tZEUS_MARK 2520, 0\n"
            "\tmov\tx20, x0\n"
            "\tmovz\tx0, #0x0008\n"
            "\tmovk\tx0, #0x8600, lsl #16\n"
            "\tmovz\tx1, #0xea60\t\t\t/* bark 60000 ms (u16 range) */\n"
            "\tmovz\tx2, #0xf618\t\t\t/* bite 63000 ms */\n"
            "\tsmc\t#0\n"
            "\tmov\tx21, x0\n"
            "\tmov\tx0, x20\n"
            "\tZEUS_MARK 2520, 200\n"
            "\tcmp\tx21, #0\n"
            "\tb.ne\tLzeus_smc_err\n"
            "\tZEUS_MARK 2520, 400\n"
            "\tb\tLzeus_smc_done\n"
            "Lzeus_smc_err:\n"
            "\tZEUS_MARK 2520, 600\n"
            "Lzeus_smc_done:\n"
            "\t/* zeus: NO VIRT_WDT_CONTROL here.  wdtpet2 (SET_TIME only, no\n"
            "\t * CONTROL) survived past the old deadline; every build that\n"
            "\t * added CONTROL(3) reset at the boot default, so the takeover\n"
            "\t * call appears to re-arm the watchdog with default times. */\n"
            "#endif\n"
            "\tZEUS_BAND 5\n"
            "\n\t// Unlock the core for debugging\n",
        ),
    ],
)

# 12 -- keep petting it from a kernel thread once the scheduler runs.
edit(
    "osfmk/prng/prng_random.c",
    [
        (
            "gunyah wdt petter",
            "__startup_func\nstatic void\nnegroni_prng_startup(void)\n{\n",
            "__startup_func\nstatic void\nnegroni_prng_startup(void)\n{\n"
            "\t/* zeus: petter disabled for the SET_TIME-only probe. */\n",
        ),
    ],
)

# The petter itself goes before the startup block (in the NEGRONI C block).
edit(
    "osfmk/prng/prng_random.c",
    [
        (
            "gunyah wdt petter body",
            "__startup_func\nstatic void\nnegroni_prng_startup(void)\n{\n",
            "/* Gunyah VM watchdog: SET_TIME/PET/CONTROL/STATUS (gh_virt_wdt). */\n"
            "extern volatile uint32_t *negroni_early_fb(void);\n"
            "\n"
            "static void\n"
            "negroni_wdt_heartbeat(unsigned int n)\n"
            "{\n"
            "\tvolatile uint32_t *fb = negroni_early_fb();\n"
            "\tunsigned int x0 = 1020u + (n % 9u) * 46u;\n"
            "\tunsigned int y, x;\n"
            "\n"
            "\tif (fb == NULL) {\n"
            "\t\treturn;\n"
            "\t}\n"
            "\t/* Bottom strip: rows past the console text area, right of the\n"
            "\t * stage bars; the console never clears this region. */\n"
            "\tfor (y = 3172u; y < 3200u; y++) {\n"
            "\t\tvolatile uint32_t *line = fb + y * 1440u;\n"
            "\t\tfor (x = x0; x < x0 + 40u; x++) {\n"
            "\t\t\tline[x] = 0xffffffffu;\n"
            "\t\t}\n"
            "\t}\n"
            "\t__asm__ volatile(\"dsb sy\" ::: \"memory\");\n"
            "}\n"
            "\n"
            "static uint64_t\n"
            "negroni_wdt_smc(uint64_t id, uint64_t a1, uint64_t a2)\n"
            "{\n"
            "\tregister uint64_t x0 __asm__(\"x0\") = id;\n"
            "\tregister uint64_t x1 __asm__(\"x1\") = a1;\n"
            "\tregister uint64_t x2 __asm__(\"x2\") = a2;\n"
            "\t__asm__ volatile(\"smc #0\"\n"
            "\t    : \"+r\"(x0)\n"
            "\t    : \"r\"(x1), \"r\"(x2)\n"
            "\t    : \"x3\", \"x4\", \"x5\", \"x6\", \"x7\", \"x8\", \"x9\", \"x10\",\n"
            "\t      \"x11\", \"x12\", \"x13\", \"x14\", \"x15\", \"x16\", \"x17\", \"memory\");\n"
            "\treturn x0;\n"
            "}\n"
            "\n"
            "static uint64_t\n"
            "negroni_wdt_smc4(uint64_t id, uint64_t a1, uint64_t a2,\n"
            "    uint64_t *o1, uint64_t *o2, uint64_t *o3)\n"
            "{\n"
            "\tregister uint64_t x0 __asm__(\"x0\") = id;\n"
            "\tregister uint64_t x1 __asm__(\"x1\") = a1;\n"
            "\tregister uint64_t x2 __asm__(\"x2\") = a2;\n"
            "\tregister uint64_t x3 __asm__(\"x3\") = 0;\n"
            "\t__asm__ volatile(\"smc #0\"\n"
            "\t    : \"+r\"(x0), \"+r\"(x1), \"+r\"(x2), \"+r\"(x3)\n"
            "\t    :\n"
            "\t    : \"x4\", \"x5\", \"x6\", \"x7\", \"x8\", \"x9\", \"x10\", \"x11\",\n"
            "\t      \"x12\", \"x13\", \"x14\", \"x15\", \"x16\", \"x17\", \"memory\");\n"
            "\tif (o1) *o1 = x1;\n"
            "\tif (o2) *o2 = x2;\n"
            "\tif (o3) *o3 = x3;\n"
            "\treturn x0;\n"
            "}\n"
            "\n"
            "static void\n"
            "negroni_wdt_pet_thread(void *arg __unused, wait_result_t wr __unused)\n"
            "{\n"
            "\tunsigned int n = 0;\n"
            "\tfor (;;) {\n"
            "\t\t/* Re-assert Android's pinned times, then pet.  Every 5 s\n"
            "\t\t * read STATUS (0x86000006): a1 bit0 = control/enabled,\n"
            "\t\t * a2 = ms since the last pet, a1 bit31 = expired.  The log\n"
            "\t\t * line doubles as the heartbeat proving this thread runs. */\n"
            "\t\tuint64_t r1 = 0, r2 = 0, r3 = 0, r0;\n"
            "\t\tnegroni_wdt_heartbeat(n);\n"
            "\t\t(void)negroni_wdt_smc(0x86000008ULL, 11000, 14000);\n"
            "\t\t(void)negroni_wdt_smc(0x86000007ULL, 0, 0);\n"
            "\t\tif ((n % 5u) == 0u) {\n"
            "\t\t\tr0 = negroni_wdt_smc4(0x86000006ULL, 0, 0, &r1, &r2, &r3);\n"
            "\t\t\tkprintf(\"zeus wdt[%u] rc=%d ctl=%d exp=%d since=%d\\n\",\n"
            "\t\t\t    n, (int)r0, (int)(r1 & 1u), (int)((r1 >> 31) & 1u),\n"
            "\t\t\t    (int)r2);\n"
            "\t\t}\n"
            "\t\tn++;\n"
            "\t\tIOSleep(1000);\n"
            "\t}\n"
            "}\n"
            "\n"
            "__startup_func\nstatic void\nnegroni_prng_startup(void)\n{\n",
        ),
    ],
)

# 13 -- honour cpus=N in the CPU bring-up loop.  startAll() parses the boot
#        arg but the loops use topology->num_cpus, and cpu5's processor_start
#        fails (KERN_FAILURE) on this firmware; cpus=5 takes the loop past
#        cpu4 and leaves the cpu5 investigation for later.
edit(
    "iokit/Kernel/arm/NegroniCPU.cpp",
    [
        (
            "cpus clamp",
            "\tuint32_t requested = 1;\n"
            '\tPE_parse_boot_argn("cpus", &requested, sizeof(requested));\n'
            '\tIOLog("NEGRONI CPU: requested=%u selected=%u (limit=%u)\\n",\n'
            "\t    requested, topology->num_cpus, NEGRONI_SMP_MAX_CPUS);\n",
            "\tuint32_t requested = 1;\n"
            '\tPE_parse_boot_argn("cpus", &requested, sizeof(requested));\n'
            '\tIOLog("NEGRONI CPU: requested=%u selected=%u (limit=%u)\\n",\n'
            "\t    requested, topology->num_cpus, NEGRONI_SMP_MAX_CPUS);\n"
            "\n"
            "\t/* zeus: honour cpus=N (cpu5's processor_start fails). */\n"
            "\tuint32_t ncpu = topology->num_cpus;\n"
            "\tif (requested >= 1 && requested < ncpu) {\n"
            "\t\tncpu = requested;\n"
            "\t}\n",
        ),
        (
            "cpus clamp loop",
            "\tfor (unsigned int i = 0; i < topology->num_cpus; i++) {\n"
            "\t\tNegroniCPU *cpu = __atomic_load_n(&negroni_cpus[i], __ATOMIC_ACQUIRE);\n"
            "\t\tkern_return_t kr = processor_start(cpu->machProcessor);\n"
            "\t\tif (kr != KERN_SUCCESS) {\n"
            '\t\t\tpanic("NEGRONI CPU: cpu=%u processor_start failed: %d", i, kr);\n'
            "\t\t}\n"
            "\t\t/* processor_start() is asynchronous for secondaries in this XNU. */\n",
            "\tfor (unsigned int i = 0; i < ncpu; i++) {\n"
            "\t\tNegroniCPU *cpu = __atomic_load_n(&negroni_cpus[i], __ATOMIC_ACQUIRE);\n"
            "\t\t/* xnu-12377 boots every CPU inside ml_processor_register; the\n"
            "\t\t * legacy processor_start() KPI is a no-op that always returns\n"
            "\t\t * KERN_FAILURE, so only wait for each CPU to report in. */\n",
        ),
    ],
)

# 14 -- stage-1 xnu has no pthread kext, and the slop 0019 builtin-pthread
#        stage is still open for xnu-12377, so bsd_init's pthread_init()
#        hits the NULL function table and panics.  Make the three shims that
#        run before userland tolerate a missing kext; the userland-facing
#        psynch/bsdthread shims keep their normal behaviour for the stage-2
#        kernelcache boot.
#        bsd_init is also the reliable point to arm the self-reset timer:
#        a boot that hangs or panics later returns to Android on its own
#        (zeusreboot=<seconds>, default 180, 0 disables).
edit(
    "bsd/pthread/pthread_shims.c",
    [
        (
            "pthread selfreset helper",
            "void\npthread_init(void)\n{\n",
            "/* zeus: reset the VM after zeusreboot seconds (default 180, 0 = off)\n"
            " * so a stuck boot returns to Android without a physical power\n"
            " * cycle.  Busy-wait on mach_absolute_time instead of IOSleep: the\n"
            " * deferred driver starts after ~25 s never run, so the timer\n"
            " * callouts look dead; the heartbeat kprintf every 10 s tells\n"
            " * whether the scheduler itself still runs. */\n"
            "extern int PE_parse_boot_argn(const char *, void *, int);\n"
            "extern void negroni_reboot(unsigned reason);\n"
            "extern uint64_t mach_absolute_time(void);\n"
            "extern void nanoseconds_to_deadline(uint64_t, uint64_t *);\n"
            "\n"
            "static void\n"
            "zeus_selfreset_thread(void *arg __unused, wait_result_t wr __unused)\n"
            "{\n"
            "\tint secs = 180;\n"
            "\tuint64_t base, step, hb, deadline;\n"
            "\tunsigned n = 0;\n"
            "\n"
            '\tPE_parse_boot_argn("zeusreboot", &secs, sizeof(secs));\n'
            "\tif (secs <= 0) {\n"
            "\t\tthread_terminate(current_thread());\n"
            "\t}\n"
            "\tnanoseconds_to_deadline(0, &base);\n"
            "\tnanoseconds_to_deadline(10ull * NSEC_PER_SEC, &hb);\n"
            "\tstep = hb - base;\n"
            "\tnanoseconds_to_deadline((uint64_t)secs * NSEC_PER_SEC, &deadline);\n"
            "\tfor (;;) {\n"
            "\t\tuint64_t now = mach_absolute_time();\n"
            "\t\tif (now >= hb) {\n"
            "\t\t\tkprintf(\"zeus selfreset alive %u s\\n\", (n + 1u) * 10u);\n"
            "\t\t\tn++;\n"
            "\t\t\thb += step;\n"
            "\t\t}\n"
            "\t\tif (now >= deadline) {\n"
            "\t\t\tkprintf(\"zeus selfreset: rebooting\\n\");\n"
            "\t\t\tnegroni_reboot(0);\n"
            "\t\t\tdeadline = now + step;   /* restart returned: wait again */\n"
            "\t\t}\n"
            "\t\t__asm__ volatile(\"yield\" ::: \"memory\");\n"
            "\t}\n"
            "}\n"
            "\n"
            "static void\n"
            "zeus_selfreset_start(void)\n"
            "{\n"
            "\tthread_t th;\n"
            "\n"
            "\tif (kernel_thread_start(&zeus_selfreset_thread, NULL, &th) == KERN_SUCCESS) {\n"
            "\t\tthread_deallocate(th);\n"
            "\t}\n"
            "}\n"
            "\n"
            "void\npthread_init(void)\n{\n",
        ),
        (
            "pthread stub init",
            '\t\tpanic("pthread kernel extension not loaded (function table is NULL).");\n'
            "\t}\n"
            "\tpthread_functions->pthread_init();\n",
            '\t\tprintf("zeus: pthread kext missing; pthread_init stubbed\\n");\n'
            "\t\tzeus_selfreset_start();\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tpthread_functions->pthread_init();\n"
            "\tzeus_selfreset_start();\n",
        ),
        (
            "pthread stub hashinit",
            "void\npth_proc_hashinit(proc_t p)\n{\n\tpthread_functions->pth_proc_hashinit(p);\n}\n",
            "void\npth_proc_hashinit(proc_t p)\n{\n"
            "\tif (pthread_functions == NULL) {\n\t\treturn;\n\t}\n"
            "\tpthread_functions->pth_proc_hashinit(p);\n}\n",
        ),
        (
            "pthread stub hashdelete",
            "void\npth_proc_hashdelete(proc_t p)\n{\n\tpthread_functions->pth_proc_hashdelete(p);\n}\n",
            "void\npth_proc_hashdelete(proc_t p)\n{\n"
            "\tif (pthread_functions == NULL) {\n\t\treturn;\n\t}\n"
            "\tpthread_functions->pth_proc_hashdelete(p);\n}\n",
        ),
    ],
)

# 15 -- the OEM bootloader does not write iBoot's /chosen
#        "kernel-ctrr-to-be-enabled" property, so ml_unsafe_kernel_text()
#        asserts in pmap setup.  No CTRR exists here: default to unsafe
#        kernel text (PPL disabled) when the property is missing.
edit(
    "osfmk/arm64/machine_routines.c",
    [
        (
            "unsafe kernel text default",
            "\tif (SecureDTLookupEntry(0, \"/chosen\", &entry) == kSuccess &&\n"
            "\t    SecureDTGetProperty(entry, \"kernel-ctrr-to-be-enabled\", &value, &size) == kSuccess &&\n"
            "\t    size == sizeof(int)) {\n"
            "\t\t_unsafe_kernel_text_initialized = true;\n"
            "\t\t_unsafe_kernel_text = (0 == *(const int *)value);\n"
            "\t}\n",
            "\tif (SecureDTLookupEntry(0, \"/chosen\", &entry) == kSuccess &&\n"
            "\t    SecureDTGetProperty(entry, \"kernel-ctrr-to-be-enabled\", &value, &size) == kSuccess &&\n"
            "\t    size == sizeof(int)) {\n"
            "\t\t_unsafe_kernel_text_initialized = true;\n"
            "\t\t_unsafe_kernel_text = (0 == *(const int *)value);\n"
            "\t} else {\n"
            "\t\t/* zeus: the OEM bootloader does not pass this iBoot\n"
            "\t\t * property.  There is no CTRR on this SoC, so the\n"
            "\t\t * kernel text is unsafe and PPL stays off. */\n"
            "\t\t_unsafe_kernel_text_initialized = true;\n"
            "\t\t_unsafe_kernel_text = true;\n"
            "\t}\n",
        ),
    ],
)

# 16 -- the system freezes ~23 s after start with no panic (the boot log's
#        last flush is at 23.3 s and even the flush thread stops): the Gunyah
#        watchdog bark arrives as SPI 32 (Android DT /hypervisor/qcom,gh-watchdog
#        interrupts = <0 0 1>) with no guest handler and re-asserts as a
#        level interrupt, starving every CPU.  Mask all SPIs at GIC init;
#        drivers re-enable their own through negroni_spi_register().
edit(
    "pexpert/arm/pe_fiq.c",
    [
        (
            "mask bootloader spis",
            "\t__builtin_arm_wsr64(\"ICC_IGRPEN1_EL1\", 1);\n"
            "\t__builtin_arm_isb(ISB_SY);\n"
            "#else\n",
            "\t__builtin_arm_wsr64(\"ICC_IGRPEN1_EL1\", 1);\n"
            "\t__builtin_arm_isb(ISB_SY);\n"
            "\t/* zeus: the bootloader-enabled SPIs (the Gunyah watchdog\n"
            "\t * bark is SPI 32) have no guest handler and storm as level\n"
            "\t * interrupts; the system froze ~23 s in.  Mask them all at\n"
            "\t * init; negroni_spi_register() re-enables each driver's\n"
            "\t * own. */\n"
            "\tfor (uint32_t n = 0; n < 32; n++) {\n"
            "\t\tgicd_write32(0x180 + 4 * n, 0xffffffffu);\n"
            "\t}\n"
            "\twhile (gicd_read32(GICD_CTLR) & GICD_CTLR_RWP) {\n"
            "\t\t;\n"
            "\t}\n"
            "#else\n",
        ),
    ],
)

# 17 -- bsd_init's stage prints are compiled out (DEBUG_BSDINIT 0) and the
#        kernel goes silent after the USB driver start, so the mount path is
#        invisible.  Turn the stage prints on: "calling loopattach",
#        "calling inittodr", "calling setconf", "vfs_mountroot" and the
#        failure "cannot mount root, errno = N" will show where it stops.
edit(
    "bsd/kern/bsd_init.c",
    [
        (
            "bsd init debug prints",
            "#define DEBUG_BSDINIT 0\n",
            "#define DEBUG_BSDINIT 1\n",
        ),
    ],
)


# 18 -- RELEASE xnu rejects static executables (no MH_DYLDLINK) outright.
#        That is the policy for a real launchd, but the stage-1 bring-up root
#        has no dyld yet, so the test init is a static LC_UNIXTHREAD Mach-O.
#        Allow it (bring-up kernel) and print when a static image is loaded.
edit(
    "bsd/kern/mach_loader.c",
    [
        (
            "zeus static exec",
            "\t\t} else {\n"
            "\t\t\t/* Check properties of static executables (disallowed except for development) */\n"
            "#if !(DEVELOPMENT || DEBUG)\n"
            "\t\t\treturn LOAD_FAILURE;\n"
            "#endif\n"
            "\t\t}\n",
            "\t\t} else {\n"
            "\t\t\t/* zeus: static bring-up executables are allowed (no dyld yet). */\n"
            "#if !(DEVELOPMENT || DEBUG)\n"
            "\t\t\tprintf(\"zeus: static executable allowed, flags=%x\\n\", header->flags);\n"
            "#endif\n"
            "\t\t}\n",
        ),
    ],
)

# 19 -- print the loader return for the init exec: a bad Mach-O panic only
#        reports EXEC_EXIT_REASON_BAD_MACHO; this shows the load_return_t.
edit(
    "bsd/kern/kern_exec.c",
    [
        (
            "zeus load ret",
            "\tlret = load_machfile(imgp, mach_header, thread, &map, &load_result);\n"
            "\tif (lret != LOAD_SUCCESS) {\n",
            "\tlret = load_machfile(imgp, mach_header, thread, &map, &load_result);\n"
            "\tprintf(\"zeus: load_machfile -> %d\\n\", lret);\n"
            "\tif (lret != LOAD_SUCCESS) {\n",
        ),
    ],
)


# 20 -- parse_machfile failures only surface as EXEC_EXIT_REASON_BAD_MACHO at
#        exec time; print the pass and the load command that failed, and the
#        state at the end of parsing (signatures, dylinker, threads, pagezero).
edit(
    "bsd/kern/mach_loader.c",
    [
        (
            "zeus parse fail",
            "\t\t\tif (ret != LOAD_SUCCESS) {\n"
            "\t\t\t\tbreak;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tif (ret != LOAD_SUCCESS) {\n",
            "\t\t\tif (ret != LOAD_SUCCESS) {\n"
            "\t\t\t\tprintf(\"zeus: parse fail pass=%d cmd=%x ret=%d\\n\", pass, lcp->cmd, ret);\n"
            "\t\t\t\tbreak;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tif (ret != LOAD_SUCCESS) {\n",
        ),
        (
            "zeus parse end",
            "\tif (ret == LOAD_SUCCESS) {\n"
            "\t\tif (!got_code_signatures && cs_process_global_enforcement()) {\n"
            "\t\t\tret = LOAD_FAILURE;\n",
            "\tprintf(\"zeus: parse end ret=%d sig=%d dyld=%d th=%d pz=%d\\n\", ret, got_code_signatures, result->needs_dynlinker, result->thread_count, result->has_pagezero);\n"
            "\tif (ret == LOAD_SUCCESS) {\n"
            "\t\tif (!got_code_signatures && cs_process_global_enforcement()) {\n"
            "\t\t\tret = LOAD_FAILURE;\n",
        ),
    ],
)

# 22 -- the static init is rejected by load_machfile before parse_machfile
#        prints anything; print the file sizes at the entry, at the size check
#        that can reject it, and right before the parse pass loop.
edit(
    "bsd/kern/mach_loader.c",
    [
        (
            "zeus load in",
            "\tif (os_add_overflow(file_offset, macho_size, &total_size) ||\n"
            "\t    total_size > file_size) {\n"
            "\t\treturn LOAD_BADMACHO;\n"
            "\t}\n",
            "\tprintf(\"zeus: load_machfile in off=%lld size=%lld file=%lld\\n\", (long long)file_offset, (long long)macho_size, (long long)file_size);\n"
            "\tif (os_add_overflow(file_offset, macho_size, &total_size) ||\n"
            "\t    total_size > file_size) {\n"
            "\t\tprintf(\"zeus: load_machfile size check failed total=%lld file=%lld\\n\", (long long)total_size, (long long)file_size);\n"
            "\t\treturn LOAD_BADMACHO;\n"
            "\t}\n",
        ),
        (
            "zeus parse start",
            "\tfor (pass = 0; pass <= 3; pass++) {\n",
            "\tprintf(\"zeus: parse start cmds=%u macho=%lld\\n\", (unsigned)cmds_size, (long long)macho_size);\n"
            "\tfor (pass = 0; pass <= 3; pass++) {\n",
        ),
    ],
)


# 23 -- trace every load command with the running return code (all passes but
#        0), and the return code at the end of each pass. The last printed
#        command is where the parse goes wrong.
edit(
    "bsd/kern/mach_loader.c",
    [
        (
            "zeus pass trace",
            "\t\t\tif (ret != LOAD_SUCCESS) {\n"
            "\t\t\t\tprintf(\"zeus: parse fail pass=%d cmd=%x ret=%d\\n\", pass, lcp->cmd, ret);\n",
            "\t\t\tif (pass != 0) {\n"
            "\t\t\t\tprintf(\"zeus: pass%d cmd=%x ret=%d\\n\", pass, lcp->cmd, ret);\n"
            "\t\t\t}\n"
            "\t\t\tif (ret != LOAD_SUCCESS) {\n"
            "\t\t\t\tprintf(\"zeus: parse fail pass=%d cmd=%x ret=%d\\n\", pass, lcp->cmd, ret);\n",
        ),
        (
            "zeus pass end",
            "\t\tif (ret != LOAD_SUCCESS) {\n"
            "\t\t\tbreak;\n"
            "\t\t}\n"
            "\t}\n"
            "\n"
            "\tprintf(\"zeus: parse end",
            "\t\tif (pass != 0) {\n"
            "\t\t\tprintf(\"zeus: pass%d end ret=%d\\n\", pass, ret);\n"
            "\t\t}\n"
            "\t\tif (ret != LOAD_SUCCESS) {\n"
            "\t\t\tbreak;\n"
            "\t\t}\n"
            "\t}\n"
            "\n"
            "\tprintf(\"zeus: parse end",
        ),
    ],
)

# 24 -- why is the HFS root read-only? print the rootrw boot-arg result and the
#        mount flags the kernel hands to HFS, and the flags HFS sees at mount.
edit(
    "bsd/vfs/vfs_subr.c",
    [
        (
            "zeus rootrw",
            "\t\t{\n\t\t\tuint32_t rootrw = 0;\n\t\t\tif (PE_parse_boot_argn(\"rootrw\", &rootrw, sizeof(rootrw)) && rootrw) {\n\t\t\t\tmp->mnt_flag &= ~MNT_RDONLY;\n\t\t\t}\n\t\t}\n",
            "\t\t{\n\t\t\tuint32_t rootrw = 0;\n\t\t\tif (PE_parse_boot_argn(\"rootrw\", &rootrw, sizeof(rootrw)) && rootrw) {\n\t\t\t\tmp->mnt_flag &= ~MNT_RDONLY;\n\t\t\t}\n\t\t\tprintf(\"zeus: rootrw=%u mnt_flag=%x\\n\", rootrw, mp->mnt_flag);\n\t\t}\n",
        ),
    ],
)

# 25 -- mount flags HFS sees: MNT_RDONLY (1) / MNT_ROOTFS (4000).
edit(
    "bsd/negroni_hfs/core/hfs_vfsops.c",
    [
        (
            "zeus hfs flags",
            "\tu_int32_t cmdflags;\n",
            "\tu_int32_t cmdflags;\n"
            "\n"
            "\tprintf(\"zeus: hfs_mount flags=%x\\n\", vfs_flags(mp));\n",
        ),
    ],
)

print("zeus customisation: " + "; ".join(report))
