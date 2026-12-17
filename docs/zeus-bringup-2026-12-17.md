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

## Update 2026-12-17 08:15 (FT-8/FT-9 touch diagnostics, FC boot pending)

- Boot 507 (M0010-EZ, kernel-130) remains the verified baseline: 0 crashes,
  Setup UI 109-120 presents/s with GPU present ~215 us.
- Boot 508 (M0010-FA, kernel-130) ran 5.5 h; retained 4 MiB ring covers last
  1.15 h, only one `searchd` sig6 crash, no touch point events logged.
- Boot 509 (M0010-FB, kernel-131 with `negronitouchlog=1` heartbeat) probed
  driver liveness only: every 5 s polls/ev/pts/id/heartbeat print, chip ID
  re-read 36 40 every time, SPI alive, ATTN=0, no FIFO events after the two
  startup status events; Setup window was not yet drawn within the 330 s dump
  (single-core boot ~7 min) so no user touch test happened. CRASH count 0.
- Root cause investigation (FT-9): pulled phone's vendor `fts_touch_spi.ko`
  (driver 5.2.4.1) and decompiled `fts_resume_work`,
  `fts_set_up_interrupts_mode`, `setScanMode`, `fts_write_charge_status`,
  `fts_set_vsync_mode`. Vendor screen-on sends `A0 00 01` (scan active),
  `A2 02 01` (wired charge), `C0 20 00` (report rate 0), `C0 18 01`
  (up-interrupts mode enable). Our driver only sent `A0 00 01`.
  Details: `docs/fts-vendor-protocol-2026-12-17.md`.
- kernel-132 adds those three vendor resume commands (pending on-device
  verification); `out/M0010-FC.img` uses dump 540000/zeusreboot 600 so the
  charging/Setup UI is reached before the dump window closes.
- Updated copies: `src/zeus_touch/kernel/negroni_touch.c`,
  `docs/ERROR-LEDGER.md` (FT-8/FT-9 entries).

### Boot 510 (M0010-FC, kernel-132) — 08:16–08:27

- Touch vendor resume commands `A2 02 01` / `C0 20 00` / `C0 18 01` all
  sent with rc=0 and status echoes received; chip ID stayed 36 40; but user
  touched visible UI (t=480..588) and heartbeat stayed ev=2 pts=0 through
  t=600. FT-9 hypothesis insufficient; touch remains unfixed (see ledger).
- Top red strip `rdar:45025536` still visible to user on boot 510.
- One CRASH in boot 510: Setup[241] SIGKILL scene-update watchdog
  (10.270 s CPU total/100%, application CPU 0.023 s/0%, visibility
  Background); Setup[271] relaunched at t≈247; UI appeared at t=480
  (24/960 colors8 → 82/960 colors3 → 24/960 colors8).
- FC screenshot state: SpringBoard[28] ~80% CPU on one core throughout,
  kernel_task ~13.5%, busy 100% even with FB STAT 0 presents/s at static UI.

### Boot 511 (M0010-FD, kernel-133 VSYNC-1) — 13:2x

- First attempt hit BUILD-08 (67 s return, no new slot); unchanged retry booted 511.
- `negronifb_vsyncticks=1`: FrameInfo entry enqueued every tick after first frame
  (`zeus vs ticks=600 ... enq=600 id=269`), but `zeus nfy` stayed 0 and SpringBoard
  main thread stayed 78-81% (timer/s ~950-1016); Setup[258] was still killed by
  scene-update watchdog at t=241 (Setup[282] relaunched, UI visible by t=357).
- QuartzCore disassembly: `frame_info_callback` -> `collect_frame_info(id)` removes
  the FrameInfo once and returns NULL for repeated ids, so repeated-id heartbeat
  entries are ignored -> VSYNC-1 as implemented is refuted.
- Next: test `negronifb_modehz=120` (published display mode 120 Hz instead of 10 Hz)
  with M0010-FE on the same kernel-133 image.

## Update 2026-12-17 17:15 (boots 512-524, two TimingElements, FW hang, SMP timebase patch)

- Boots 512-515 (mode 60/120Hz + castep, kernel-134..136): SpringBoard main
  thread single-core spin unchanged (timer/s ~950-1000, busy 100%); 60Hz
  combination had one 0-CRASH run but no reliable fix.
- Boot 517 (M0010-FN, kernel-136): single TimingElements (1440x3200@120Hz) +
  ColorElements RGB8.  `IOMFBDisplay::update_framebuffer_locked` only calls
  `update_digital_modes()` when `ColorElements > 1 || TimingElements >= 2`;
  single timing skipped parsing -> invalid Mode -1, mode never valid.
- Two TimingElements fix (kernel-137+, `src/negroni-fb/NegroniFramebuffer-twotim.cpp`):
  publish ID1 120Hz (0x780000) and ID2 60Hz (0x3c0000), shared ColorElements.
  Boots 518-524: `zeus prop ser TimingElements len=740`, ColorElements
  len=216; `zeus prop q disp0.ColorElements/TimingElements` hit;
  `PreferredTimingElements`/`DisplayAttributes` queried; `zeus gb backboardd
  id=0x40 ... sout=44`; **`zeus sel23 colour=1 timing=1 in=2`** proves
  QuartzCore parsed ModeSet and set the digital out mode.
- Result: `NEGRONI FB STAT` presents/s rose from 0 to peaks of **114-121**
  (gpu path, copy ~214-240us) in boots 520/522/523; **boot 522 (M0010-FS,
  kernel-141) had 0 CRASH**, Setup[280] survived, fbpx colors 7 (first
  clear fix of Setup's initial scene-update watchdog).  Still open:
  boots 520/521/523 had Setup sig9 0x8badf00d scene-update watchdog in some
  runs; late boot 522/521 still busy% 100 on one core, timer/s 1400-2300,
  backboardd 35-52%, SpringBoard 11-41%.  SMP sampling (boot 521) shows
  backboardd display.primary in `display_timer_callback -> vsync_callback ->
  render_for_time -> finish_update -> OGL::MetalContext::flush` and
  SpringBoard main in `CA::Transaction::commit -> Layer::collect_animations_`
  deep recursion.  The earlier "mode=0 -> heartbeat inf -> timer 0" story is
  refuted: bl-517 timer dump had x20+0xe0=0x2580 (= CAHostTimeWithTime(500us))
  and CA time_scale is correct; source of zero CADisplayTimer period unproven.
- Device hang (❌): kernel-144 / M0010-FW used the unsafe diagnostic sampler
  (`snaps[192]`, spin mode sampling all threads of SpringBoard+backboardd
  every 4s).  First boot hit BUILD-08; retry 16:09:16 fastboot OKAY and the
  phone never returned adb/fastboot/TWRP; Windows shows only RNDIS
  VID_1209 PID_0001 Problem 10 without re-enumeration.  No admin rights for
  pnputil restart / usbipd bind.  Phone needs physical restart (long-press
  power).  Safe sampler (`exception.c` snaps[48], `negroni_sample.c` no spin)
  restored before kernel-145.
- SMP root cause (old boots 210-213, cpus=2): both cores tick for 300s but
  `busy% 100 100`, ipi/s ~4200/core; per-CPU tick probe shows CPU0 vs CPU1
  `mach_absolute_time()` differ by a constant ~0.214 s over 300s -> Gunyah
  gives each vCPU a different CNTVOFF while `cpu_base_timebase` is common,
  so cross-CPU timer deadlines are badly skewed -> scheduler timer/IPI storm.
  Fix compiled as **kernel-145** (`patches/xnu/zeus-smp-timebase-2026-12-17.patch`,
  `scripts/zeus/zeus_smp_patch.py`): boot/secondary handshake in `cpu.c`
  aligns each secondary's `cpu_base_timebase` (called at top of
  `arm_init_cpu`, boot half in `NegroniCPU::startAll` with IOLog
  `NEGRONI CPU: cpu=%u timebase synced base=0x...`); with `cpus>1`
  `user_timebase_type()` returns USER_TIMEBASE_NONE so libsystem uses the
  mach time traps returning synchronized kernel time.
- Build: kernel-145 raw 16,992,160 B sha256 75a42d54..., kmake215 rc=0
  (0 errors), signed 47092 auth.  Images ready (not booted):
  `out/M0010-FX.img` (cpus=1 safe baseline, sha256 881cba44..., reboot 240s)
  and `out/M0010-FY.img` (MU_CPUS=2, sha256 bbee4d50..., reboot 240s).
  Next after device physical restart: boot FY first, check timebase synced,
  timer/ipi rates, no `NEGRONI timebase:` panic, Setup survival and stable
  presents; then evaluate cpus=4/8.  Ledger updated with DISP/SMP/hang entries.
