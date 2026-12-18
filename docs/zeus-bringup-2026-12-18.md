# zeus iOS 26 bring-up — 2026-12-18 (overnight)

Kernel under test: **kernel-156** (raw sha256 `0b911f1269f41f003c60560fa7d13a52f7a97b3ee5b98fb207af9bbe30175afc`),
signed `work/kernel-M0010-156.signed.macho`; images `out/M0010-GK.img` (cpus=2, sleep=0, dump=160000,
reboot=330), `out/M0010-GL.img` (cpus=2, reboot=220), `out/M0010-GM.img` (cpus=1, dump=200000, reboot=240),
`out/M0010-GN.img` (cpus=1, dump=280000, reboot=330). All use `negronifb_sleep=0` and
`negroniadreno=22 negroniadreno_keep=1 negronitop=2 negronitouchlog=1`.

## 1. Display wake garble: bypassed with `negronifb_sleep=0`

User report before sleep: On first-activation screen the "你好" text appears but no background; after
auto-sleep, the screen is garbled on wake (sleep/wake transitions themselves smooth).

- In `NegroniBacklight.cpp`, `negronifb_sleep=0` keeps `fPanelOn=true`: the off edge fades DBV to 0 and
  draws black pixels, with **no DCS 0x28/0x10 sleep and no wakePanel on-command/PPS re-init**.
- Boot 539/541 (M0010-GJ/GK) logs:
  `display off (fade 8–14 ms, DCS sleep skipped)` / `display on (sleep-out 0 ms, DCS skipped, panel DBV 8/12)`.
  Several auto-sleep/wake cycles ran; 0 CRASH / no panic; 330 s selfreset normal.
- The earlier wake failure (`negronifb_sleep=1`, boot 536) sent the 94-packet on-command + PPS and got
  `TE on: 1 TE 0 frames tear 0xc` first wake, then `TE MISSING: 0 TE 0 frames tear 0x0` on later wakes.
  Whether the physical garble is gone is awaiting visual confirmation (user absent overnight).

## 2. Missing UI background: RenderBox built-in custom effects (`custom_fn`)

Boot 539 MLOG dump and boot 540 trace plugin logs:

- `RenderBox.framework/default.metallib` loads (1,218,728 B, 82 functions).
- `SpringBoard` loads `SetupAssistantSupportUI.framework/default.metallib` (97,504 B, 9 funcs) and
  `IconRendering.framework/default.metallib` (105,492 B, 14 funcs: `clampToEdges_v1`,
  `simplifiedShapeAwareGradientMask_v1`, `glow_v1`, `glassHighlight_v1`, `sdfFill_v1`, ...).
- For each built-in custom effect RenderBox creates an `MTLFunction` via `MTLFunctionDescriptor`:
  `name='clampToEdges_v1' specialized='custom_fn' constants=no library=14 funcs`, then passes it in
  `fragmentLinkedFunctions.privateFunctions` (trace: `pipeline 'custom_effect:clampToEdges_v1' linked
  v=0/0/0 f=0/1/0`). The shaders (`custom_effect_fragment`, `primitive_custom_fragment`) call a visible
  function stub named `custom_fn`.
- metal2vulkan originally keyed linked functions by the stage library name (`clampToEdges_v1`), so the
  compile failed with `Compile(NeedsInput(LinkedFunction { symbol: "custom_fn" }))`; after only renaming
  the link key it failed with `Compile(InvalidDescriptor(LinkedFunction { name: "custom_fn", problem:
  NotVisible }))`, because the AIR linker looks up a visible definition by that name in the linked module.
- **Fix** (server metal2vulkan + bridge, Mac frontend; backups `*.before.linkname*`):
  - `metal2vulkan`: `LinkedFunction.link_name`; `LinkedKey.name` (stub/link name = `specializedName`) and
    `LinkedKey.symbol` (definition symbol = library function name) separate; `compile.rs` propagates both
    into AIR `LinkedName { name, symbol }`; `compile/key.rs` hashes `symbol` when different; `table.rs`
    matches both.
  - `metal2vulkan-air/canon/link.rs`: `LinkedName.symbol`; `plan()` resolves the visible definition by
    `symbol` (falls back to `name`), candidate types use `symbol`.
  - `metal2vulkan-runtime`: `Function.link_name`, `set_link_name`, `linked_function()` passes it,
    `duplicate_linked_name()` uses link name.
  - bridge C API `nmb_function_set_link_name`; frontend `newFunctionWithDescriptor:error:` sets it from
    `descriptor.specializedName`; added `pipeline '<label>' linked v=… f=…` and `function descriptor
    name=… specialized=…` trace logs.
- Plugin rebuilt with the new bridge: `26,031,168 B`, sha256
  `f159920757e4cbf5caa1088cfe36e3ca89855189f900da1a28335982dfd2a9b5`, signature 6111 pages ok.
  Boots 542/543 (M0010-GL, cpus=2) had an SMP IPI storm (`busy% 100 100 ipi/s 11k–13k`) that delayed
  Setup to t≈213; the 220 s reboot cut it off before the custom-effect path. Boot 544 (M0010-GM,
  cpus=1) reached Hello text but not `IconRendering` before its 240 s reboot. M0010-GN (cpus=1, 330 s)
  was started to exercise the fixed path.

## 3. Touch (still pts=0)

- PM8008J LDO3 (touch AVDD 3.3 V) verified working after adding TLMM EGPIO bit12 on GPIO206/207
  (`en=0x80`, 3300 mV; matches TWRP).
- Full vendor TWRP sequence mirrored; `touchmode C1 05` matches TWRP `00 01 00 00 03 ab 3a`.
- kernel-156 fixes the heartbeat timer formula (`*5`, 5 s interval instead of `/5` 0.2 s): boot 541 has
  52 heartbeat lines over 267 s (polls 479…26752); still `ev=1(+0) pts=0(+0) attn=0`, no contact events.
- Boots 537/538 (kernel-155 + `negronifb_sleep=0` + dump) truncated at ~50 s with
  `busy% 99 99 timer/s ~5–6k`; this refutes the earlier claim that CNTPCT alone fixed the ~50 s truncation.
  Kernel-145 handshake `base=-1` tick showed the two CNTVCT counters differed by only 1 tick in that
  boot; the SMP IPI/timer storm root cause is still open.

## 4. Boot 552 (M0010-GO, kernel-157 + diag2 plugin): custom-effect compile fix verified; background still black

- **kernel-157** adds `negroni_tb_probe_cb` in `NegroniCPU.cpp` `startAll()` (`cpu_xcall(1, ...)` reads CPU1
  `cntvct_el0/cntpct_el0/mach_absolute_time`). Raw sha256 `6045b771…`, signed
  `work/kernel-M0010-157.signed.macho`, `out/M0010-GO.img` sha256 `8b9fbec7…` (cpus=2, dump=180000,
  reboot=300, `negronifb_sleep=0`). diag2 plugin sha256 `fd5161a8…`.
- **Timebase probe** (boot 552 line 136):
  `NEGRONI TB: cpu=1 boot vct=5069037272..5069037347 pct=5069037273 | target vct=5069037330 pct=5069037331 mach=5069037332 | dvct=58 dpct=58 dmach=60`.
  CPU0/CPU1 CNTVCT/CNTPCT differ by 58 ticks (~3 µs), so the earlier 0.214 s CNTVOFF skew explanation for
  the SMP timer/IPI storm is refuted (`🚫`); storm root cause still open.
- **RenderBox custom-effect fix verified on device**: `IconRendering.framework/default.metallib` loaded
  (14 functions); `clampToEdges_v1`, `simplifiedShapeAwareGradientMask_v1`, `glow_v1` linked
  (`pipeline 'custom_effect:clampToEdges_v1' linked v=0/0/0 f=0/1/0`), `primitive_custom:glassHighlight_v1
  linked`; **0 render pipeline refusals** in the whole bootlog (only binary archive refusals remain).
- **Background still black**: framebuffer ASCII shows Hello text, top red strip, bottom pill on black;
  `fbpx` 82/960 colors at t=130–174, 4–16 colors after wake. SetupAssistantSupportUI pipelines
  (`backgroundVertex/backgroundFragment`, `backgroundVertex/fadeFragment`, `textVertex/textFragment`) all
  compile `ok=1`. `backgroundFragment` AIR samples `texture2d<float, sample> backgroundTexture` at rotated
  UV and multiplies by `BackgroundUniforms {float, float, i32}`; missing background therefore means the
  texture (wallpaper snapshot) is nil/black or the uniform is zero.
- Offline analysis (`work/x/SetupAssistantSupportUI`, 886,248 B): background texture comes from
  `SASBookendWallpaperProvider` → `SASWallpaperWorkspaceSnapshotFetcher` (variant 0, PRUISPosterWorkspace /
  PRSPosterRoleLockScreen / FBSceneSnapshot IOSurface → UIImage → texture; on failure may fall back to
  `SASPoster...SnapshotRequestFetcher` variant 1: PRSService `fetchPosterSnapshotsWithRequest:completion:`)
  or `SASWallpaperPosterSnapshotRequestFetcher`; strings include `"Bookend texture is somehow nil."`,
  `"No background texture!"`, `"Fail to create texture!"`, `"WorkspaceSnapshotFetcher: Error fetching
  snapshot: %@, attempt: %i"`, `"PosterSnapshotRequestFetcher: fetchPosterSnapshotsWithRequest failed with
  error: %@, attempt: %i"`. SetupAssistantSupportUI does not reference RenderBox/IconRendering.
- MLOG in boot 552: SpringBoard loaded 56 pipelines in 41.9 s (longest 14.1 s), first command buffer
  completed 68.7 s after device opened; PosterBoard[186] runs (30% CPU) but no `NMTL[186]` logs.
- Next (in progress): HD3 plugin logs large texture creation/`replaceRegion` pixels and the
  background/fade/text encoder binds (fragment texture 0, bytes/buffer 0, draws) to see whether the
  wallpaper snapshot texture is produced, nil, or black.

## 5. Background investigation boots 553-599 (M0010-GO, kernel-157)

All M0010-GO boots use `out/M0010-GO.img` (kernel-157, cpus=2, `MU_TOUCH=1`, args
`negroniadreno=22 negroniadreno_keep=1 negronitop=2 negronitouchlog=1 negronifb_sleep=0
negronifiledump_ms=180000`, reboot=300). Early-boot flakiness persists (~50-75% of attempts die at
fbpx t~50-55 with NMTL=0 / launchd IPC flood); retry loops (max 10-15) eventually succeed.

- **HD3 (boot 553)**: custom-effect pipeline compile fix confirmed again (0 render pipeline refusals).
  HelloMetalLayer only ever draws `textVertex/textFragment`; background/fade pipelines compile but are
  never set or drawn. Boot 553 had the first SpringBoard Turnip SIGSEGV (see below).
- **HD4-HD8 (boots 554-568/572)**: `SASBookendWallpaperProvider` `_initWithVariant=0` creates
  `SASWallpaperWorkspaceSnapshotFetcher` and calls `fetch`, but its `PRSWallpaperLocationStateObserver`
  never receives updates. PRSWallpaperObserver BSService connections are created (endpoint ->
  BSServiceInitiatingConnection) but no `notifyInitialUpdatesComplete`. Backtrace (HD8, boot 572)
  showed why: `- [PRSWallpaperObserver invalidate]` comes from `SASBookendWallpaperProvider .cxx_destruct`
  after `SASFigCaptureSession screenCaptureController:didReceiveSampleBuffer:transformFlags:` ->
  `SASCaptureSessionTextureDataSource captureSession:receivedSampleBuffer:` -> SpringBoard
  `setBackgroundTextureDataSource:`. FigCapture screen capture replaces the wallpaper provider ~2 s
  after activation; its sample buffers are the background source.
  - HD4 bug fixed in h5: swizzled factory methods must return `id` (h4 declared `void`, causing
    `-[SASBookendWallpaperProvider fetch] unrecognized selector`, 4 SpringBoard SIGABRTs in boot 554).
- **HD9-HD11 (boots 572-574)**: capture view is a `UIView` 375x812 whose layer name is
  `"UIView (PBUIPosterWallpaperRemoteViewController)"`. Sample buffers arrive repeatedly; backend creates
  `NBTexture 376x812 fmt=555 (BGR10_XR_sRGB)` from an IOSurface OSType `0x77333072` (w30r), succeeds;
  `bookendTexture` returns that texture; `onReadyBlock` fires then clears. But pixel probes reading the
  IOSurface base address show the captured picture is **all black** (`nz=0/256` over 16x16 grid,
  `p0=00000000 pc=00000000`). `HelloMetalLayer setOpaque` starts 1 then becomes 0
  (`enableBackgroundRenderPass` at offset 0xb0). Bug fixed in h11: surface-backed NBTexture has no
  `.buffer`; read `NBTexture.surface` with `IOSurfaceGetBaseAddress/BytesPerRow`.
- **HD12-HD17 (boots 584-592)**: PaperBoardUI classes all found and hooked (`HD15 SWZ classes ...
  wp=1 pwr=1 pvc=1 pvw=1 pvv=1 pvh=1 wm=1 cap=1 fig=1 lso=1 wo=1 bs=1`).
  - `PBUIPosterViewController averageColorForVariant:0/1 -> nil`; `_updatePosterScenesForReasons 0x2`
    repeated; `_updateFallbackView` sets black; `newImageProviderView` returns `PBUISnapshotReplicaView`
    with zero frame; `imageForWallpaperStyle:variant:traitCollection:` returns `PBUIDynamicProviderWrapper`.
  - No configuration injection method is ever called: `setConfiguration:withAnimationSettings:`,
    `setAssociatedPosterConfiguration:...`, `updateConfiguration:`, manager setters — all 0 calls.
  - `PBUIPosterWallpaperRemoteViewController.wallpaperConfigurationManager` is a valid
    `PBUIWallpaperConfigurationManager` (375x812, scale 3, iPhone N56) with data stores
    `/var/mobile/Library/SpringBoard/` + `PBUIWallpaperDefaultsDomain homeScreenWallpapers = { none = ... }`.
  - Direct queries (HD17, boot 592): `wallpaperConfigurationForVariant:0/1` returns
    `<PBUIWallpaperConfiguration: wallpaperType: color; wallpaperColor: UIExtendedGrayColorSpace 0 1>`
    (pure black); `includingValuesForTypes:~0` adds a 206x446 black PNG thumbnail (4445 B).
- **HD18/HD19 (boots 595/599)**: `WKDefaultWallpaperManager` resolves default wallpaper cleanly for
  deviceProductType `iPhone10,3`: `defaultWallpaperBundle` is `<WKWallpaperBundle: identifierString=7565;
  version=1; name/family="iOS 17"; isAppearanceAware=YES>`, loaded lookup plist has
  `default -> {collectionIdentifier=62879BFA-F700-4384-83E1-7AD1CC0D0817; wallpaperIdentifier=7565}`.
  `PBFWallpaperKitBridge` is **nil in SpringBoard** (PosterBoard.framework is only loaded in the
  PosterBoard daemon), so hero-poster decision cannot be observed from SpringBoard.
  - h17 bug fixed in h19: loop over variant 0..2 threw on variant 2 and skipped the WK query; limited to
    0..1 with @try/@catch.
- **Offline PosterBoard analysis (dyld cache image 744)**: `-[PBFWallpaperKitBridge
  shouldInstallHeroPosterAsDefaultLockScreenWallpaper]` (0x21fdda868) returns YES only if
  `defaultWallpaperIdentifier` resolves (non-nil, true here) **and** `-[PBUIWallpaperConfiguration
  wallpaperType] == 4`; log strings: "Color is set, we migrated, and there's no existing wallpaper -
  returning YES." vs "A preference has been set, going with legacy wallpaper -- returning NO".
  `+[PBFInitialPosterHelper initialPosterConfigurationsWithModelCoordinatorProvider:role:]` (0x21fdf1144)
  logs "Setting up default wallpaper(s)", tries to set up the collection extension ("Error setting up
  collection extension: %@", "Hero Poster default wallpaper was setup: %@"), otherwise falls back to
  legacy poster ("No configuration path yet... let's setup a legacy poster.", "Generated legacy poster
  successfully."). `Collections~iphone.plist` in the root lists 10 UUIDs but only 4 collection dirs exist
  (iOS_17 62879BFA, Clownfish 56828A29, Stripe 2939274C, Bokeh D4894D14); 6 are missing.
  `PaperBoardUI` has `restoreDefaultWallpaperForAllVariantsAndNotify:` with string "Hello NOT iPad,
  trying to restoreDefaultWallpaperForAllVariantsAndNotify? not today.".

### Persistent crashes / issues

- **SpringBoard Turnip crashes** (4 occurrences): boots 553 (sig11 pc 0x149416ae0), 573 (sig10
  pc 0x149415ea0), 587 (sig11 pc 0x149c7d608), 599 (sig11 pc 0x149815078 far 0x14f280000). Always in
  libvulkan_freedreno (turnip) near IOSurface base region; SpringBoard restarts and UI may go black.
  Unfixed.
- **Setup scene-update watchdog SIGKILL** `0x8badf00d` (boots 587, 591, ...) under 100% CPU. Unfixed.
- **Early boot hang** at fbpx t~50-55 (~50-75% attempts) remains; `out/M0010-GP.img` (kernel-157 +
  `negronitrace=1`, sha256 `b0eb1a05...`) built but not yet used.

## 6. Probe helper plan (in progress, boot ~600)

To see PosterBoard's view of the world (it has no Metal device, so the NegroniMetal plugin never loads
there), build a standalone arm64e ad-hoc-signed helper `work/zeusprobe` launched by a temporary
LaunchDaemon plist `/System/Library/LaunchDaemons/com.zeus.probe.plist` written via NEGROUSR payload Q
(`work/payload-Q-probe.bin`, sha256 `0bfe5508...`, 5 entries: plugin h19, metal.log, env, probe binary,
plist). The helper waits 110 s, writes `ZPROBE ...` lines to `/dev/console` (captured in bootlog), lists
`/private/var/mobile/Library/{,PosterBoard,SpringBoard,Preferences}`, dumps `com.apple.PosterBoard.plist`
/ `com.apple.PaperBoard.plist` / `com.apple.springboard.plist`, loads PosterBoard.framework and queries
`PBFWallpaperKitBridge defaultBridge` (`shouldInstallHeroPosterAsDefaultLockScreenWallpaper` etc.),
queries `WKDefaultWallpaperManager` fields, tries private `OSLogStore localStoreAndReturnError:` filtered
to PosterBoard/SpringBoard wallpaper messages, then unlinks its own plist/binary so the root returns to
a clean state when payload Q is replaced. Binary sha256 `d0438523...`.

## 7. Probe helper injection via launchd cache (boot 603/604, M0010-GQ)

- Boot 601 (payload R, plist in `/System/Library/LaunchDaemons` only): installed 6 entries, but launchd never
  exec'd `zeusprobe`; `launchd.bin` / `/usr/libexec/launchd_cache_loader` analysis showed launchd gets its
  system service table from the signed cache `/System/Library/xpc/launchd.plist` (2,272,713 B binary plist,
  691 LaunchDaemons entries) via `launchd_cache_loader`; plain directory scanning does not happen (or cache
  overrides it).
- `launchd_cache_loader` decompilation: reads `kern.bootargs`, parses `launchd_unsecure_cache=<n>`; if nonzero,
  logs "Using unsecure cache" and sends the cache plist with no signature check; otherwise verifies detached
  `.sig` and asks AMFI trust cache (our `NEGRONI AMFI` stub answers every trust-cache query "trusted", so a
  modified cache still passes).
- M0010-GQ (`out/M0010-GQ.img`, sha256 `5c87d2d6780e866246e31ff5a31488a3c1da094d9de70b8d83b5e975b7df970c`,
  kernel-157, same args as M0010-GO + `launchd_unsecure_cache=1`, reboot=300) and payload S (modified cache
  written to root's `/System/Library/xpc/launchd.plist`, plus dir `/private/var/db/zeusprobe`, `zeusprobe3`
  with private logging entitlements, h19 plugin, env) worked:
  **boot 604** (`work/bl-604.txt`, 41,506 lines, 0 CRASH, full 300 s) shows `exec zeusprobe` at t≈119 and
  `ZPROBE start2 pid=84 uid=0 argc=1` at t≈200. However helper startup under 100% CPU contention took ~80 s
  from exec to main; its `sleep(110)` would wake after the 300 s reboot, so no probe diagnostics were emitted.
- Boot 604 observations: Setup wallpaper provider activation moved late (`HD4 WP _initWithVariant` at t≈215),
  `HD12 averageColorForVariant -> nil` still, cap bookend texture black; two plugin hook passes (t≈116 and
  t≈215); no SpringBoard crash this boot.
- Next: payload 2 (`work/payload-2-probe3c2.bin`, sha256 `209322544b68e8f62547d5c02c3e9a1a32d4f3a6b6ac89073fb3e389f7c4dd6d`,
  cache job ProgramArguments `[zeusprobe, "20"]`, plus same plist in LaunchDaemons, zeusprobe3) pushed;
  boot retry on M0010-GQ in progress. Original cache kept at `work/launchd-cache.plist`; payload 3 can restore it
  (or payload 0) when dropping the probe entry.

## 8. Boot 606 probe result (payload 2 with zeusprobe3 arg=20, M0010-GQ)

- Boot 606 (full 300 s, 0 CRASH, `work/bl-606.txt`; copy of slot log) RR: `exec zeusprobe` at t≈114,
  `ZPROBE start2 pid=84 uid=0 argc=2` at t≈202 (≈88 s from exec to main; helper still used
  open("/dev/console", O_APPEND)), `woke2` at t≈225 after sleep 20, tracev3 scan ran until ≈t=288,
  `done2` at t≈289.
- **`/private/var/mobile/Library/PosterBoard` does not exist** (`opendir` errno=2); same for
  DataStore/Collections/Posters and SpringBoard/PosterBoard. PosterBoard pid 227 is alive (stat=2),
  as are SpringBoard[28], Setup[238], backboardd[62], lsd[103] (237 processes total).
- Preferences: `com.apple.PosterBoard.unprotectedUserDefaults.plist` exists (208 B, mtime 2026-12-09
  00:03); `com.apple.PosterBoard.plist`, `com.apple.PaperBoard.plist`, `com.apple.posterboardservices.plist`
  do not exist. `com.apple.springboard.plist` has `SBHomeScreenWallpapers = { none = {...} }` and
  `SBLockScreenWallpapers = { none = {...} }` (the black legacy config source).
- `OSLogStore` was `0x0` because OSLog.framework was not loaded in the helper (not linked or dlopened).
  Raw tracev3 scanning across Persist files is mostly useless (os_log payloads compressed; only one hit:
  `Special/000000000000018c.tracev3: <RBSAssertionDescriptor| "initializing PRSWallpaperObserver-PBUIPoster...`).
- Interpretation: PosterBoard runs but has not created its data directory or default poster. Could be
  stuck very early (dependency/PlugInKit/dyld) or crashing silently. Next probe (`zeusprobe6`, payload 2
  rebuilt) skips tracev3 scan, switches console logging to inherited stderr fd (plus metal.log truncation
  dual-log as kernel MLOG backup), dlopens OSLog/LoggingSupport and queries OSLogStore with a PosterBoard
  predicate, dumps unprotected defaults, stats mobile/Library permissions, filters CrashReporter for
  PosterBoard/SpringBoard logs, lists Containers/Shared/SystemGroup, and queries
  `PBFWallpaperKitBridge` / `WKDefaultWallpaperManager` after dlopen PosterBoard.framework.
- Probe6 boot: try1/try2 early failures (slots 607/608, fbpx t≈54, "came back adb after 145–147 s");
  try3 full boot in progress.

## 9. Boot 609: probe6 not launched (MSYS path conversion bug in launchd cache)

- Boot 607/608 were early failures (fbpx t≈54, "came back adb after 145–147 s"). Boot 609 was full 300 s,
  0 CRASH, `NEGRONI USR installed 7 entries`, launchd_cache_loader `Sending validated cache to launchd`
  (cdhash trusted), but no `exec zeusprobe`/ZPROBE and no PosterBoard at all in the log (391 execs vs
  486 in boot 606).
- Cause: when regenerating `work/launchd-cache-probe.plist` via `python work/make_launchd_cache_probe.py
  ... /private/var/db/zeusprobe/zeusprobe 35`, Git Bash MSYS path conversion rewrote the argv path to
  `D:/Git/private/var/db/zeusprobe/zeusprobe`; the cache job therefore had a bogus ProgramArguments[0].
  (Also confirmed: kernel prints `kern.bootargs truncated to 127 of 597 bytes for launchd_cache_loader`,
  so boot-args after byte 127 are invisible to launchd_cache_loader; the modified cache works via the
  NEGRONI AMFI trust-cache stub answering the detached-signature cdhash as trusted.)
- Fix: regenerate with `MSYS_NO_PATHCONV=1 ... /private/var/db/zeusprobe/zeusprobe 35`; verified
  ProgramArguments in `launchd-cache-probe.plist` and `com.zeus.probe.plist` both point at
  `/private/var/db/zeusprobe/zeusprobe` with arg `35`; rebuilt payload 2 (sha256
  `faa406bf3af869ed803a7177b9d0943f19a8af3f02a599be3441d5bb985c2b16`), pushed to phone; fresh retry
  loop with fixed payload started 08:48.

## 10. Boot 611 probe6 result (fixed cache/payload, M0010-GQ)

- `exec zeusprobe` t≈132; helper opened metal.log (main entry) at t≈165; sleep(35) → diagnostics completed
  before the kernel MLOG dump at t≈213, which captured the full 33,593-byte probe output (stderr fd output did
  not reach the console log; the metal.log dual-log backup is what made the data visible).
- **`PBFWallpaperKitBridge shouldInstallHeroPosterAsDefaultLockScreenWallpaper = 1`** (hero poster *should*
  be installed); `dataMigratorDeterminedLegacyWallpaperMigrationRequired = 0`;
  `shouldInstallCollectionsPosterAsDefaultLockScreenWallpaper` method is absent.
  `WKDefaultWallpaperManager` default bundle valid.
- **Still no `/private/var/mobile/Library/PosterBoard`** (`stat errno=2`).
  `/private/var/mobile/Library` mode 711 uid 501 gid 501; `.../SpringBoard` mode 755 uid 501.
  `/private/var/mobile/Containers/Shared` exists with `AppGroup` (size 2686), but
  `Containers/Shared/SystemGroup` is missing (`errno=2`). PosterBoard[218] is alive (stat=2).
- `com.apple.PosterBoard.unprotectedUserDefaults.plist` keys: `StashedDeviceType=iPhone10,3`,
  `PBF_RESET_FILE_PROTECTIONS=0`, `PBF_LOCALE_IDENTIFIER=en_US`, `SnapshotsBuildVersion=23F77`,
  `PBF_LOCALE_DID_CHANGE=0`. No `com.apple.PosterBoard.plist` / PaperBoard / posterboardservices plists.
  `com.apple.springboard.plist` still has only `SBHomeScreenWallpapers = { none = ... }`,
  `SBLockScreenWallpapers = { none = ... }`.
- CrashReporter filter was saturated by old SpringBoard-2026-12-14 `.ips` entries (40 cap); no PosterBoard
  entries in the sampled listing.
- OSLog on iOS 26.5: `OSLogStore` class exists after dlopen OSLog/LoggingSupport, but
  `localStoreAndReturnError:` is absent (`responds local=0 scope=1 url=1`), and `storeWithScope:0` returns nil
  with nil error → public OSLogStore can only read the current process. System logs cannot be read this way;
  next diagnostic is kernel thread sampling of PosterBoard via `out/M0010-GS.img`
  (`negronisample=PosterBoard,SpringBoard,backboardd,lsd,runningboardd`).

## 11. Kernel sampler on PosterBoard (boot 613/614, M0010-GS) and directory test (boot 615)

- M0010-GS image adds `negronisample=PosterBoard,SpringBoard,backboardd,lsd,runningboardd`
  (sha256 `270fe51a…`). Full boot 613 (`work/bl-gs.txt`) has samples at t≈88, 208, once at 298; 0 CRASH.
- Derived shared cache slide = `0x17294000` (verified `_mach_msg2_trap = 0x232284ccc` via ipsw a2s).
  PosterBoard[228] sample at t≈208 has only 3 threads:
  - t0: `_mach_msg2_trap+8 ← _mach_msg2_internal ← mach_msg_overwrite ← mach_msg ←
    __CFRunLoopServiceMachPort ← CFRunLoopRun ← ... ← GSEventRunModal ← -[UIApplication _run] ←
    _UIApplicationMain ← Swift UIApplicationMain ← start` (idle main runloop);
  - t1: `UIEventFetcher threadMain → -[NSRunLoop runUntilDate:]` idle;
  - t2: `__workq_kernreturn+8 ← __pthread_wqthread+368` idle.
  → PosterBoard launched fully (after exec t≈90) but never initializes its data store / BSService; it is not
  stuck in dyld/loading.
- Boot 611 probe6 results (full MLOG captured): `shouldInstallHeroPosterAsDefaultLockScreenWallpaper=1`,
  `dataMigratorDeterminedLegacyWallpaperMigrationRequired=0`; `/private/var/mobile/Library/PosterBoard`
  missing; `/private/var/mobile/Containers/Shared/SystemGroup` missing (while `Shared/AppGroup` exists);
  unprotected defaults keys: StashedDeviceType=iPhone10,3, PBF_RESET_FILE_PROTECTIONS=0,
  PBF_LOCALE_IDENTIFIER=en_US, SnapshotsBuildVersion=23F77, PBF_LOCALE_DID_CHANGE=0. OSLogStore on iOS
  only supports current-process scope (`localStoreAndReturnError:` absent; `storeWithScope:0` nil).
- Payload 5 (`ce5c99b6…`) creates `/private/var/mobile/Library/PosterBoard` and
  `/private/var/mobile/Containers/Shared/SystemGroup` (mode 0777 root) at boot plus probe6+plugin.
  Boot 615 (`work/bl-dir.txt`, 0 CRASH, `NEGRONI USR installed 9 entries`) still showed `averageColor ->
  nil` at t≈92-99; probe6 main entered t≈188, sleep 35 → woke after the kernel MLOG dump at t≈214, so only
  34 B `ZPROBE start2` was captured; no conclusion on whether PosterBoard used the directory.
- Next image M0010-GU (`fee42cc0…`, same as GQ but `negronifiledump_ms=230000`, reboot=300) lets probe6's
  output land before the MLOG dump (~t≈270); retry loop running to settle whether directory creation makes
  PosterBoard initialize data store / create poster / make the Hello background non-black.
