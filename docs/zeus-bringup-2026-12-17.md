# zeus iOS 26 bring-up snapshot — 2026-12-17 (overnight session)

State at 01:30 CST (see ERROR-LEDGER.md for evidence per entry):

- Latest tested boot: **boot 506 / M0010-EY** (kernel-129, single CPU, `MU_TOUCH=1`,
  full GPU args). UI Setup/charging screens render via GPU 2D scaled present
  (sustained 113-120 presented frames/s over 7 s during Setup animation, GPU
  blit ~216 us); touch driver initialises (ST FingerTipS over bit-banged SPI),
  FIFO polling works (physical finger tap still to be logged after the IRQ
  polarity fix; FIFO is polled unconditionally every 10 ms).
- Crash fixes verified on device: sharingd SIGSEGV eliminated (boot 504:
  14 -> 0), MessagesBlastDoor eliminated (boot 505: 7 -> 0), liveactivitiesd
  SIGTRAP eliminated (boot 506: 15 -> 0); boot 506 had only one RunningBoard
  scene-update watchdog kill of first-launch Setup (relaunched as pid 273,
  Setup UI shown). `cryptexd` libimage4 IODT node fix (kernel-130, FT-7) is
  packed in M0010-EZ and being tested.
- Consolidated kernel diff: `patches/xnu/zeus-bringup-2026-12-17-kernel-fixes.patch`
  (touch driver + RPMh ldoc2, NOJOP PAC strip in status.c, sandbox op2 in
  negroni_amfi.c, main_qos in pthread_shims.c, IODT product/manifest nodes in
  NegroniPlatformExpert.cpp).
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
