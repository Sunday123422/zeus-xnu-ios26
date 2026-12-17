# zeus ST FingerTipS (FTS) SPI vendor protocol notes (2026-12-17)

Source of truth: the phone's own HyperOS4 vendor module
`/vendor/lib/modules/1.1/fts_touch_spi.ko` (686,024 B, driver string
"driver spi ver: 5.2.4.1"), pulled through TWRP adb to `work/fts_touch_spi.ko`
(not committed: vendor binary). ELF symbols are intact; decompiled with zword.

## Transport

- SPI mode 0, 8-bit, max 12 MHz (`fts@0`, QUPV3 SE4 `spi@990000`), active-low CS.
- Chip ID read: write 5 bytes `FB 20 00 00 00`, read 3 bytes, discard first
  dummy (`DUMMY_FIFO=1`); expect `36 40` on zeus.
- FIFO read: write `87`, read `1 + 8*N` bytes, discard first dummy. Each event
  is 8 bytes. Event `43 01 <cmd0> <cmd1> <cmd2> ...` is a status echo for a
  command sent earlier (e.g. `A0 00 01`).

## Vendor screen-on (resume) command sequence

From `fts_resume_work` / `fts_mode_handler` / helper decompilations:

| order | helper | command bytes | meaning |
|---|---|---|---|
| 1 | `setScanMode(0x00, 0x01)` | `A0 00 01` | active multi-touch scan |
| 2 | `fts_write_charge_status(2)` | `A2 02 01` | wired-charging noise profile |
| 3 | `fts_set_report_rate(0)` | `C0 20 00` | report rate 0 (vendor log: 120 Hz default) |
| 4 | `fts_up_interrups_mode(1)` | `C0 18 01` | enable "up interrupts" mode |
| opt | `fts_set_vsync_mode(fps)` | `C0 17 ...` | vsync-aligned scan; vendor prints fps:120 |

On suspend: `C0 18 00` (disable up-interrupts), `A0 01 00` (scan off sense).
`fts_write_charge_status` subcommand values observed: `A2 02 00` disable,
`A2 02 01` wired, `A2 03 00`/wireless variant (vendor echo strings).

## Why this matters for zeus bring-up

The first custom kernel driver (FT-1..FT-8) only sent `A0 00 01` after reset.
The IC answered reset-ready (`03`), chip-ID (`36 40`), FIFO reads, and echoed
`A0 00 01`, but never produced touch point events. The vendor module always
sends `C0 18 01` on screen-on; missing this "up interrupts mode" command is
the leading explanation (FT-9). kernel-132 adds `A2 02 01`, `C0 20 00`,
`C0 18 01` after scan active and logs their rc.

## Boot 510 (M0010-FC) result: still no touch points

All four commands were sent (`rc=0`) and their status echoes came back
(`43 01 a0 00 01`, `43 01 a2 02 01`, `43 01 c0 20 00`, `43 01 c0 18 01`),
chip ID stayed `36 40`, driver heartbeat ran to t=600 s, and the user touched
the visible UI (fbpx t=480..588..) — yet pts stayed 0 and no contact/HID event
was logged. So the resume commands alone are not sufficient. Remaining vendor
paths to inspect: `fts_fw_update` / `fts_init_sensing` (does each cold boot
download `st_fts_l2.ftb`?), `fts_set_cur_value(mode=10, value=3)`,
`fts_set_vsync_mode` (`C0 17 ...`), `fts_enable_thp_onoff`, and the full
probe/init command sequence. See ERROR-LEDGER FT-9.
