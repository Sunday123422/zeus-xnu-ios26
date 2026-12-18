# zeus bring-up — 2026-12-18 night → 2026-12-19 morning

Autonomous overnight session on boot 705 → 753 (`kernel-156..174`, images GJ..HM).
Everything below was run with `fastboot boot` only; no partition was flashed.

## Outcome in one paragraph

- **Best image so far:** `out/M0010-HM.img` (`kernel-174`, raw sha256 `54da931004c7cdc934eb6439a4c2da7bab6f0d6e8105a250ca6e34f321cc4adf`, signed `ceb58849b558cc77337d39a349aaafddd8475243dd91e7997a311503701ceb16`, image sha256 `bd7bf4397c798cddb8f7273396605238e54f194f76ffcea8262fc8bc1e2a83c6`), with NEGROUSR payload 62 on userdata (NegroniMetal plugin `h41` sha256 `0966c2b355ef519645dd82f60fb07d664cccd2044c2b091a9511fad611c880f0`, inject `h58` sha256 `9caff48ab536afcd2b416b887bcbe66104c12b8d6624d8552bbbad62e4d79e9b`).
- **Boot 753 (M0010-HM, 460 s):** GPU pool active (`0x941004000..0x97fffffff`, 1007 MiB), no SIGBUS, no kernel panic, no `MISSING`/uncaught exception, no `NEGRONI WIRED: refused`, no texture OOM. Only one PosterBoard launch watchdog kill (`0x8badf00d`, 30 s) followed by a healthy relaunch (`pid 346`).
- **Active lock-screen poster is persistent and its renderer runs:** H25 `activeLock nonnil` / `active.cfg` non-nil, active config `com.apple.PaperBoard.LegacyPoster:configuration:LegacyPoster(EC31D405-…)`, H25 `createSelect` returns `PRSService Code=1 "Deprecated."` (no XPC crash). `LegacyPoster` allocates full-screen `1125x2436` surfaces and submits GPU work; SpringBoard creates its full-screen surfaces successfully; `zeus fbpx` still shows non-black pixels (colors 10–16, max `ffffff`) up to t=403.
- **Not yet confirmed by a human:** whether the wallpaper is visibly on screen, the top red bar, and touch (`pts=0`, `attn=1`, `attnlow=0` — no finger touched the screen during these boots). Touch driver logic in kernel-174 is the same k168 active-scan code.

## Timeline (ledger entries 0538–0563)

1. **Wake garble** stayed fixed via `negronifb_sleep=0`.
2. **PosterBoard data store** — traced `errno=-1` in `ensureFileSystemIntegrity` to NSURL resource-value methods on the XNU/HFS+ root; inject `h55` swizzled `pbf_URLConformsToExpectedResourceValues:error:` → YES, `PBFPosterModelStoreCoordinator _accessQueue_applyResourceValuesForURLs:expectedResourceValues:synchronous:` → no-op, and `pf_setExcludedFromBackup:error:`/`pbf_setFileProtection:error:`/`pbf_setPurgable:error:` → YES. Boot 732 (HF4) then created/activated a poster config (`H25R activeLock nonnil`, `active.cfg`), confirming the chain.
3. **Control experiment boot 733** (no-op inject): without those swizzles the data store fails at startup (`Data store could not be created…`), activeLock nil, zero crashes. Swizzles must run every boot.
4. **Injection race fixed (h58)** — h57's `poster_thread` called `_stateLock_*` internals without the lock, corrupting `os_unfair_lock`: boot 734 had three `__os_unfair_lock_corruption_abort` deaths inside `_stateLock_enqueueReloadDescriptorsOperation` → `pushPosterDescriptorsToProactive`. h58 drops `poster_thread` entirely and keeps only the swizzles + exception logger; PosterBoard crashes became 0.
5. **Metal SPI gaps fixed (h39→h41)**:
   - `NBFunction bitCodeHash/baseFunctionHash/functionConstantSpecializationHash` (32-byte SHA-256), `arguments`, `returnType`, etc.
   - `NBLibrary libraryId/hashBytes:`, `NBObject uniqueIdentifier`, resource SPI `isComplete/resourceSize/...`, `newTextureViewWithDescriptor:`, pipeline SPIs.
   - `NBBlitEncoder copyFromTexture:sourceSlice:sourceLevel:toTexture:destinationSlice:destinationLevel:sliceCount:levelCount:` (the wallpaper renderer's whole-subresource copy; MercuryPosterExtension crashed on it in boot 734).
   - `NativeBridgeMetalDevice featureProfile` (SBRendererService crash), `supportsSampleCount:`, other iOS 26 answers, `NBResidencySet`.
   - `newLibraryWithStitchedDescriptor*` / `newDynamicLibrary*` refused with NSError so `_MTLDevice` cannot reach `-MTLCompilerStitchingRequest` → `-[NBFunction libraryData]` abort (SBRendererService crash in boot 735).
6. **SpringBoard memory wall** — boot 737 with h41: zero crashes, but SpringBoard grew to 1154 MiB and hit the 2662 MiB wired guard; 410 `NEGRONI SURF: SpringBoard create 1125x2436 … -> 0xe00002bd` retries and 4 GPU-buffer refusals. Cause: `RedwoodGPU: pool off: no negronigpu_pool` — every WC GPU buffer used wired kernel RAM.
7. **GPU write-combine pool brought up on zeus**:
   - XNU manages a 4 GiB window at `0x841004000..0x941004000` (`vm_first_phys/vm_last_phys`); real bank 2 is `0x840000000..0x980000000` (5 GiB, `device/iomem.txt` lines 319/321). Free region above XNU: `0x941004000..0x980000000` ≈ 1007 MiB.
   - k172 auto-derived `pool base = round_up_page(vm_last_phys)` and 1007 MiB.
   - Boot 744–751 panicked in `__bzero+0x48` (`dc zva` on the pool's write-combine mapping); k173 replaced that zeroing with a `volatile uint64_t *` store loop + `dsb sy`.
   - Boot 752 then crashed many user processes with `sig 10 code 0x100000101` (EXC_ARM_DA_ALIGN) inside `__platform_memmove+0xdc`: `is_dram_addr(pa)` uses ADT `dram-size` (4 GiB), so the pool pages were outside `gDramSize` and pmap mapped WC as Device-GRE (POSTED_COMBINED_REORDERED), which rejects unaligned accesses. k174 extends `gDramSize` to bank-2 end `0x980000000` in `osfmk/arm/arm_init.c` (`#if defined(NEGRONI)`). Boot 753 confirmed: `gDramBase=0x840000000 gDramSize=0x140000000`, pool 1007 MiB, no SIGBUS/panic/refusals.

## Key files archived here

- `docs/ERROR-LEDGER.md` — entries up to **0563** (full evidence lines, hashes, failure/fix marks).
- `scripts/zeus/make_negrousr.py` — payload builder with branches through 62 (plugin/probe/inject binaries are imported from `work/` paths on the build host, not embedded).
- `scripts/zeus/inject.m` — h58 inject tool: NSURL/PosterBoard store swizzles, file-system prep, uncaught NSException logger, no internal data-store thread.
- `scripts/zeus/NegroniGPU_k174.cpp` — zeus `RedwoodGPU` with 1536 MiB client cap, auto pool base above XNU window, DC-ZVA-free pool zeroing, pool diagnostics.
- `scripts/zeus/arm_init_k174.c` — `osfmk/arm/arm_init.c` with `gDramSize` extended to the real bank-2 end for zeus.
- `scripts/zeus/negroni_touch_k168.c` — current touch driver (normal active scan, no `A0 03 12`, RAWF/attnlow heartbeat).
- `scripts/zeus/mac_frontend_actual_h41.mm` — h36 frontend + iOS 26 Metal SPI additions (runs as NegroniMetal plugin frontend).

## Next steps (needs user at the phone unless noted)

1. **Visual check on M0010-HM:** wake / unlock the phone, confirm whether the lock-screen background is now visibly drawn (the log chain says LegacyPoster configured + full-screen surfaces + GPU submissions), whether the top small red bar is still there, and whether the UI still shows only Hello/black.
2. **Touch validation:** touch the screen while M0010-HM is running and check `ZEUS TOUCH: hb ... attnlow=… pts=…` / `contact` lines in the boot log. If still `pts=0 attnlow=0` with real touches, next targets: ATTN/FIFO polling model (only read FIFO on ATTN), HW register `0x200000A9` bit4 difference vs TWRP (`0400FA86` vs `0410FA86`), and firmware config/status events (`43 14`).
3. **PosterBoard cold-start watchdog:** one 30 s launch-watchdog kill in boot 753; probe/injection sleeps may contribute — consider shortening probe delay / reducing boot-time churn once visual baseline is confirmed.
4. **Remaining backlog:** red top bar, `SBRendererService`/`chronod`/others stability passes, early-exit boots (~140–150 s flakes seen across images), CPU/IPI/performance work from earlier notes.

## Device state after this session

Device returned to **fastboot** after `oc_cycle` (M0010-HM full boot 753 read back through TWRP). Userdata holds payload 62. No `fastboot flash` was used.
