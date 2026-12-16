# zeus iOS 26 bring-up snapshot — 2026-12-17 (overnight session)

State at 01:30 CST (see ERROR-LEDGER.md for evidence per entry):

- Latest tested boot: **boot 507 / M0010-EZ** (kernel-130, single CPU, `MU_TOUCH=1`,
  full GPU args): **zero CRASH lines** in the whole boot (`grep -c "CRASH "` = 0).
  Setup UI is shown and Setup[260] runs normally; GPU 2D scaled present sustains
  109-120 swaps/presents per second with GPU 100% and ~215 us blit during the
  Setup animation; `IODeviceTree:/product` and `/chosen/manifest-properties`
  are published (FT-7), so SpringBoard/backboardd see the product node and
  libimage4 no longer panics. Touch driver (ST FTS over bit-banged SPI) runs
  normally (`id 36 40 ok`, ready=0, scan A0 00 01, unconditional 10 ms FIFO
  polling); the physical finger touch event is the only remaining verification
  (user was asleep; M0010-FA is left running with `zeusreboot=28800` and
  `negronitouchlog=1` for that test).
- Crash fixes verified on device: sharingd SIGSEGV eliminated (boot 504:
  14 -> 0), MessagesBlastDoor eliminated (boot 505: 7 -> 0), liveactivitiesd
  SIGTRAP and main-QoS/logd CPU starvation eliminated (boot 506: 15 -> 0),
  cryptexd/libimage4 IODT nodes added (boot 507: 0 crashes).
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
