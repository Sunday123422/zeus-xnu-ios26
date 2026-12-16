# zeus iOS 26 bring-up snapshot — 2026-12-17 (overnight session)

State at 01:30 CST (see ERROR-LEDGER.md for evidence per entry):

- Latest tested boot: **boot 503 / M0010-EV** (kernel-126, single CPU, `MU_TOUCH=1`,
  full GPU args). UI charging screen renders via GPU 2D scaled present; touch
  driver initialises (ST FingerTipS over bit-banged SPI), FIFO polling works.
- Images built (local, not committed): M0010-ER/ET/EV (booted), M0010-EW
  (kernel-127 crash fixes, boot in progress).
- Kernel sources active on Mac (M0010):
  - `iokit/Kernel/arm/NegroniFramebuffer.cpp` (0446 GPU 2D scaled present)
  - `bsd/dev/negroni_touch.c` + `bsd/dev/zeus_touch/{tlmm.h,gpio_spi.h,fts_proto.h}`
    (FT-1..FT-3, copies in `src/zeus_touch/kernel/`)
  - `bsd/dev/negroni_rpmh.c` (ldoc2 1800 mV vote for touch DVDD)
  - `osfmk/arm64/status.c` (FT-4: strip PAC bits from bsdthread_register function
    pointers for NOJOP/arm64 processes; fixes sharingd `_start_wqthread` crash)
  - `bsd/kern/negroni_amfi.c` (FT-4: sandbox op 2 self-check for BlastDoor
    services with `com.apple.private.security.enable-state-flags`)
- Build recipe: Mac M0010 `NPROC=10 KERNEL_CONFIG=RELEASE ARCH_STRING=arm64e
  bash scripts/ios26/kernel-make.sh`; raw kernel 16,975,128 B (kernel-127,
  sha256 8bb562bd...); signed with work/sign-kernel.py (QARMA5+PAuth2 seed,
  TSZ17/TBI0, 47092 auth); packed with oc_mkimg.py.
- Bootargs required for UI: `negroniadreno=22 negroniadreno_keep=1 negronitop=2`
  (forgetting these leaves SpringBoard/Setup spinning without GPU).
- Known open items: liveactivitiesd BoardServices `unknown qos` trap, MacinTalkAUSP
  check-in timeout, AccessibilityUIS watchdog, physical finger tap not yet logged
  after the IRQ-polarity fix (unconditional FIFO polling is in kernel-126/127),
  single-core CPU saturation / SMP (cpus>1 hangs), red `rdar:45025536` UIKit strip.
