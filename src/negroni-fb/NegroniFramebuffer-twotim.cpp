/*
 * Built-in IOMobileFramebuffer for NEGRONI: the ABL's continuous-splash
 * framebuffer (1080x2412 a8r8g8b8 in RAM, the panel scans it out by
 * itself) as the main display, driven by CoreAnimation's CPU renderer.
 *
 * IOMobileFramebuffer.framework (iOS 16.7) counts /arm-io children with
 * device_type "display-subsystem", waits for that many services matching
 * IOServiceMatching("IOMobileFramebuffer"), opens each with type 0 and
 * reads canvas-width/canvas-height from the service's provider. The class
 * here (AppleCLCD, an IOMobileFramebuffer) matches the /arm-io/disp0 nub.
 *
 * User client selectors used by CoreAnimation:
 *   3  GetLayerDefaultSurface [layer, ?] -> [IOSurface port name]
 *   4  SwapBegin -> [swap id]
 *   5  SwapEnd, struct 0x46c: +0x50 swap id, +0x54 IOSurface id per layer
 *      (4 layers), +0x64 rect a / +0xc4 rect b per layer (int x,y,w,h),
 *      +0x104 enabled layer mask
 *   6  SwapWait, 7 GetID, 8 GetDisplaySize -> [w, h],
 *   12 RequestPowerChange [state]: 0 = display off (backboardd, power
 *      button / auto-lock), else on. Off writes the panel memory black on
 *      the next vsync tick (0275: stores only, ~3 ms; before: 7 read-modify-
 *      write passes over the write-combined memory, ~1 s each, the work loop
 *      blocked for 7 s), then the backlight sets DBV 0 and puts the panel to
 *      sleep (0258) and the tick runs slowly until on again.
 *   18 IsMainDisplay,
 *   28 GetDotPitch, 72 Enable/DisableNotifications [func, refcon, type, 0]
 * Everything else is accepted and logged once.
 *
 * SwapEnd copies the enabled layers' surfaces into the panel memory (no
 * scaling, CPU copy). Vsync (notification type 5) is a 120 Hz timer that
 * sends (count, mach_absolute_time, 0) as 32-bit halves to clients that
 * enabled it, through the port they registered (IOConnectSetNotificationPort).
 *
 * GPU present (patch 0231, boot-arg negronifb_gpu, default 1): a swapped
 * layer whose surface the GPU rendered (RedwoodGPU marks it at submission,
 * NegroniSurface::gpuFence) is copied into the panel memory by the A730's 2D
 * engine (NegroniGPUPresent), queued behind the render on the GPU's ring: no
 * CPU copy and no wait, at every vsync tick (NEGRONI_FB_VSYNC_US, 120 Hz) or
 * negronifb_gpuhz frames a second if that is lower.
 * Its surface is held in use (IOSurfaceIsInUse, state page +0x18) from SwapEnd
 * until the copy's fence is done, so CoreAnimation renders the next frame into
 * another surface of its swap chain: the source side is double-buffered. The
 * panel side is not: ABL's display engine keeps scanning its one buffer (a
 * flip needs DPU programming, README-gpu-kernel.md), and the copy (well under
 * a millisecond for 10 MB) can land mid-scan. Every other layer, and any frame
 * the GPU cannot take, goes the CPU way below (negronifb_gpu=0: always), after
 * the GPU's copies of the same frame and with the CPU's stale lines over a
 * GPU-written surface dropped first.
 *
 * Zero-copy scanout (patch 0234, boot-arg negronifb_zerocopy=1, default 0):
 * the display engine (SM8450 SDE) fetches backboardd's framebuffers itself.
 * start() reads the engine's state (read only, always; boot-arg
 * negronifb_dpuprobe=0 skips it) and finds the source pipe(s) whose address
 * is the panel memory (ABL's splash layout). When the layout is the expected
 * one, the rest of ABL's splash region becomes display slots that
 * NegroniSurface.cpp gives backboardd's canvas-sized BGRA framebuffers. A swap
 * of one such framebuffer alone, full canvas, is then shown by pointing the
 * pipes at it (source address, stride, crop offset of the centred panel part)
 * and a CTL flush: the engine takes the new address at its next frame start
 * (the panel's 120 Hz refresh), so nothing tears and no CPU or GPU copies the
 * frame. A GPU-rendered one is flipped once its fence is done (checked every
 * vsync tick, nobody waits); for a CPU-rendered one the rows CoreAnimation
 * wrote (the swaps' dirty regions) are cleaned from the CPU caches first. The
 * shown and the pending framebuffer stay held in use; SwapWait (selector 6)
 * answers 0 only when the swap it names is on screen (0254: else kIOReturnBusy
 * at once, in every mode; before 0254 it waited up to 50 ms, as the S9 port,
 * external/ios-s9 0096). The clock shift is done in the framebuffer
 * itself while it is shown and undone before CoreAnimation gets it back. Any
 * other frame takes the copy paths above, and the pipes go back to the panel
 * memory once it holds that frame; display off and a panic do that too. No
 * zero-copy with negronibadge=1, with the console drawn over the GUI
 * (negronifb_noconsole=0) or with negronifb_shift.
 *
 * Per-second statistics (patch 0252, boot-arg negronifb_stats, default 1, 0 = off):
 * once a second the vsync timer logs one "NEGRONI FB STAT:" line with the swaps,
 * the frames shown by each path (CPU copy, GPU copy, zero-copy flip), the time
 * of present() (CPU copy or GPU submit), the late vsync ticks (0254: more than half
 * a NEGRONI_FB_VSYNC_US period after their deadline, and each deadline skipped), and
 * the SwapWait calls (time in the call, calls answered "busy" (0254; before: calls that
 * hit NEGRONI_ZC_WAIT_MS)); 0254 adds the
 * ticks that left a frame pending for its GPU fence and the frames given up on. The
 * counters start again each line.
 *
 * Refresh rate for CoreAnimation (patch 0253, boot-arg negronifb_carefresh, default 1, 0 = off):
 * QuartzCore (20H392 AppleCLCDDisplay::heartbeat_rate) takes its base quantum from the
 * "IOMFBDisplayRefresh" dictionary of this service (displayRefreshStepMachTime in mach ticks,
 * then displayMinRefreshInterval) and falls back to 1/60 s without it. The property gives it
 * one vsync period (NEGRONI_FB_VSYNC_US), and the vsync notification's third value (the
 * interval, IOMFBServer::vsync_callback) carries the same tick count instead of 0.
 *
 * Display modes for CoreAnimation (patch 0364, boot-arg negronifb_modes, default 1, 0 = off): the
 * properties TimingElements and ColorElements (one timing: the presented size at negronifb_modehz,
 * default the panel rate divided by the negronifb_hz copy interval (120 with negronifb_hz=120), as SyncRate/PreciseSyncRate in 16.16 fixed point; one 8-bit RGB colour
 * mode), read by IOMobileFramebufferGetSupportedDigitalOutModes (20H392 IOMobileFramebuffer
 * kern_GetSupportedDigitalOutModes), and GetBlock (selector 79) block 0x40 at offset 0 (the second
 * scalar) = the current mode's colour and timing id at +4/+8 (IOMobileFramebufferGetDigitalOutMode
 * reads 40 bytes; QuartzCore
 * IOMFBDisplay::fetch_current_iomfb_mode matches them against the modes). QuartzCore keeps the rate as
 * bits 29..53 of its Display::Mode; -[CADisplayMode refreshRate] = round(that / 65536), and
 * UIScreen.maximumFramesPerSecond = round(FBSDisplayConfiguration.refreshRate) of the current mode.
 * Without a mode CADisplayMode falls back to the display's refresh interval. Port of HakiOS
 * MiniIOMobileFramebuffer.cpp publishModes()/GetBlock (APSL 2.0, a derivative of Apple's XNU like this
 * kernel; HakiOS LICENSE item 1, (c) 2025-2026 the HakiOS authors). The VRR idle rate (0259) is a
 * kernel matter and does not change the published mode.
 *
 * Vsync tick without GPU waits (patch 0254): the timer is armed for fixed deadlines (the one
 * before + NEGRONI_FB_VSYNC_US), so the period does not depend on the work of the handler; a
 * deadline that has passed is skipped (counted as a late tick). The tick never waits for a
 * render: swap() keeps the newest GPU fence of the frame's surfaces, and a frame whose fence is
 * not done stays pending (nothing copied, nothing flipped) until a later tick (a "gpu-wait
 * skip"). A newer swap replaces it, but the first frame that waits is kept as the older one
 * and shown if its fence passes first, so a GPU slower than CoreAnimation still shows frames.
 * A slow GPU is waited for. A fence is given up only when it is pending for more than
 * NEGRONI_FB_GPU_GIVEUP_MS since the tick first saw it AND a GPU client has closed since then
 * (its work may be the one left on the ring), or when the GPU has written no fence for
 * NEGRONI_FB_GPU_STUCK_MS (hung; RedwoodGPU's own stop rule is the same 2 s): the frame is then
 * copied by the CPU (log once per surface). A GPU the driver declared stopped answers every
 * fence as done. The waits left on the tick are for the frame's own 2D copy (the render is
 * done before it is queued), at most NEGRONI_FB_GPU_COPY_WAIT_MS.
 *
 * Clock shift after the GPU copy (patch 0256): negronifb_clockshift moves the status bar's
 * left ear in the panel memory by hand (negroni_shift_clock). On a frame the GPU 2D engine
 * copies, the CPU must shift only after that copy has reached the panel memory: a shift on
 * rows the engine has not written yet shifts the previous frame's (already shifted) rows a
 * second time, and the engine then writes the new rows unshifted around them (fragments of
 * digits beside the clock, the top of the lock screen's date garbled). The tick waits for the
 * copy's fence (at most NEGRONI_FB_GPU_COPY_WAIT_MS); when it is not done in time the shift
 * is kept pending (fShiftFence) and done by the next tick that finds the fence done. The
 * strip is the status bar only: NEGRONI_FB_CLOCK_ROWS panel rows (boot-arg
 * negronifb_clockrows=N, 1..300), 120 = the 44 pt status bar at 3x (132 logical rows) less
 * the 12 rows above the panel (fOffY); the old 150 reached 54 pt, into the lock screen's
 * date line.
 *
 * Vsync after the frame, clock shift inside the copy (patch 0267): the tick queues its frame and
 * publishes the swap id before it sends the vsync notification (negronifb_notifylate, default 1),
 * so CoreAnimation's SwapWait right after the notification finds the id done instead of running
 * out its 1 ms retry and skipping a heartbeat. negronifb_clockshift is applied by the copy itself
 * (negronifb_clockcopy, default 1): the GPU copies the status bar strip as four rectangles (rows
 * below it, its left half n pixels to the right, the n pixels pushed out at the middle to the left
 * edge, its right half) in one submission, the CPU path copies the strip rows the same way; the
 * write-combined panel memory is never read back or rewritten after the copy.
 *
 * The panel memory itself is published as an IOSurface and returned as the
 * default framebuffer surface. The kernel text console keeps drawing over
 * the GUI by default: boot-arg negronifb_noconsole=1 stops drawing it from
 * the first swap on (it still reaches the persistent log; panics draw).
 */
#include "NegroniSurface.h"
#include "NegroniGPU.h"

extern "C" int negroni_console_muted;     /* osfmk/console/serial_console.c */
extern "C" void negroni_adreno_maybe_late(void);   /* oc: OC46 */
extern "C" uint32_t negroni_adreno_late_value(void);   /* oc: OC57 */
extern "C" char negroni_gpu_badge[24];   /* bsd/dev/negroni_adreno.c */
extern "C" uint32_t negroni_gpu_badge_color;
extern "C" uint32_t negroni_gpu_ui_swaps;       /* bsd/dev/negroni_adreno.c (0286): the GPU DCVS UI floor */
extern "C" uint32_t negroni_gpu_late_frames;    /* 0384: frames held for the GPU, the governor's late-frame step */
extern "C" void negroni_gpu_display(bool on);   /* 0384: display power for the GPU governor and slumber */
extern "C" char negroni_wifi_badge[24];   /* bsd/dev/negroni_wifi.c */
extern "C" uint32_t negroni_wifi_badge_color;
extern "C" unsigned char iso_font[256 * 16];
extern "C" bool negroni_backlight_display_off(uint32_t fade_ms);  /* NegroniBacklight.cpp (0258) */
extern "C" bool negroni_backlight_display_on(void);
extern "C" void negroni_backlight_panic(void);

#if defined(NEGRONI)
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/libkern.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOSharedDataQueue.h>
    /* 0390u: the FrameInfo queue */
#include <IOKit/system.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <sys/proc.h>
#include <kern/thread_call.h>

/*
 * The DPU registers (528 KiB) map from kernel_map, not io_submap: io_submap is 8 MiB for the whole
 * kernel (osfmk/arm/io_map.c) and the GPU ladder + Wi-Fi survey + ADSP fill it (notes "io_submap").
 * VM_WIMG_IO (osfmk/arm/memory_types.h) = 0x7, Device memory, the type ml_io_map uses.
 */
extern "C" vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, uint32_t flags);
extern "C" void ml_io_unmap(vm_offset_t addr, vm_size_t size);
#define NEGRONI_WIMG_IO                   0x7u
extern "C" void negroni_fb_panic(void);
extern "C" int negroni_fb_te_wait(uint32_t frames, uint32_t timeout_ms);   /* 0353: bsd/dev/negroni_fp.c */
static vm_offset_t negroni_fb_te_intf;    /* 0353: INTF_1 once teInit mapped it (0 = TE counter off) */

enum {
	kNegroniFBGetLayerDefaultSurface  = 3,
	kNegroniFBSwapBegin               = 4,
	kNegroniFBSwapEnd                 = 5,
	kNegroniFBSwapWait                = 6,
	kNegroniFBGetID                   = 7,
	kNegroniFBGetDisplaySize          = 8,
	kNegroniFBRequestPowerChange      = 12,
	kNegroniFBIsMainDisplay           = 18,
	kNegroniFBGetDotPitch             = 28,
	kNegroniFBNotifications           = 72,
	kNegroniFBGetBlock                = 79,   /* 0364: block 0x40 = the current mode (colour, timing id) */
};

#define NEGRONI_FB_SWAP_REC_SIZE          0x46c
#define NEGRONI_FB_LAYERS                 4
#define NEGRONI_FB_NOTIFY_TYPES           8
#define NEGRONI_FB_NOTIFY_VSYNC           5
#define NEGRONI_FB_VSYNC_US               8333    /* 120 Hz, the panel's native rate */
#define NEGRONI_FB_OFF_TICKS              12      /* 0258: vsync periods per tick while the display is off (100 ms) */
/*
 * 0382 (README-power-idle.md): display-asleep state for the pollers (negroni_usb.c, negroni_keys.c,
 * negroni_touch.c, NegroniBattery.cpp, negroni_dpu.c read it; 1 from the first slow tick after the
 * DCS sleep until RequestPowerChange(1)). Dark for NEGRONI_FB_OFF_SLOW_MS: the off tick becomes
 * negronifb_offtick_ms (default 500; 100 = the old 0258 tick); negronifb_offnotify=0 also stops the
 * vsync notifications to the clients while dark (default 1: they go out on each off tick as before).
 * While dark, the per-second FB/TE/VRR lines print only when something happened, or every
 * negronifb_offstat_s (default 60).
 */
#define NEGRONI_FB_OFF_SLOW_MS            5000
extern "C" {
int negroni_display_asleep;
}
static uint32_t negroni_fb_offtick_ms = 500;
static uint32_t negroni_fb_offnotify = 1;
static uint32_t negroni_fb_offstat_s = 60;
static uint32_t negroni_fb_asleep_on = 1;        /* negronifb_asleep=0: the flag stays 0 (every dark poller as before) */
#define NEGRONI_FB_DOT_PITCH              458     /* ppi, as the iPhone X panel */
/*
 * The iOS userland only has status bar / layout data for real iPhone
 * screens (UIKit: "No status bar visual provider for screen", the red
 * rdar://45025538 bar for 360x800 points). The display is therefore
 * presented as the iPhone X panel, 1125x2436 (375x812 points @3x), and the
 * centered 1080x2412 part of it is shown on the 1080x2412 panel.
 * Boot-arg negronifb_native=1 presents the real panel size instead.
 */
#define NEGRONI_FB_LOGICAL_W              1125
#define NEGRONI_FB_LOGICAL_H              2436
#define NEGRONI_FB_FORMAT_BGRA            0x42475241

void negroni_backlight_attach(IOService *provider);            /* NegroniBacklight.cpp */
extern "C" void negroni_dsi_esd_start(void);                   /* bsd/dev/negroni_dsi.c (0293) */
extern "C" void negroni_dpu_start(uintptr_t mdss, uint32_t ctlOff);       /* bsd/dev/negroni_dpu.c (0295) */
extern "C" bool negroni_dpu_te_since(uint64_t now, uint64_t *sinceNs);
extern "C" void negroni_log_append(const char *, int);
extern IOSharedDataQueue *gNegESQueue;   /* 0390z: from NegroniAccel.cpp */
extern "C" void ndpu_power_probe(void);
extern "C" int snprintf(char *, size_t, const char *, ...);
extern "C" bool negroni_dpu_te_count(uint32_t *count, uint64_t *lastAbs);   /* 0389 */
extern "C" void negroni_dpu_tick(uint64_t now, uint64_t lastSwapAbs, uint32_t presentedID, bool frameDone, bool powerOff);

class IOMobileFramebuffer : public IOService {
	OSDeclareDefaultStructors(IOMobileFramebuffer);
};

OSDefineMetaClassAndStructors(IOMobileFramebuffer, IOService);

class AppleH1CLCD : public IOService {
	OSDeclareDefaultStructors(AppleH1CLCD);
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(AppleH1CLCD, IOService);

bool
AppleH1CLCD::start(IOService *provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	registerService();
	return true;
}

/*
 * Zero-copy scanout (0234): the SM8450 SDE as the phone's device tree describes it
 * (out/live.dts qcom,mdss_mdp@ae00000: qcom,sde-sspp-off, qcom,sde-ctl-off, offsets from MDSS
 * 0x0ae00000) and the register layout of Qualcomm's sde_hw_sspp.c / sde_hw_ctl.c (Linux
 * dpu_hw_sspp.c / dpu_hw_ctl.c: the same offsets and CTL_FLUSH bits).
 */
#define NEGRONI_MDSS_PA                   0x0ae00000UL
#define NEGRONI_MDSS_LEN                  0x84000
#define NEGRONI_SPLASH_PA                 0xb8000000ULL   /* cont_splash_region, 0x2b00000 (DT, Mu "Display Reserved") */
#define NEGRONI_SPLASH_END                (0xb8000000ULL + 0x2b00000ULL)
#define NEGRONI_ZC_SLOTS                  3
#define NEGRONI_ZC_LATCH_TICKS            12      /* 100 ms without the engine taking a flush: zero-copy off */
#define NEGRONI_ZC_WAIT_MS                50      /* longest SwapWait before 0254 (now: no wait) */
#define NEGRONI_FB_CLOCK_ROWS             120     /* 0256: the clock shift's panel rows (negronifb_clockrows) */
/*
 * 0391: the clock band. The 0256/0267 strip (panel rows 0..120 = CA rows 12..132, the whole 44 pt status bar) also
 * moved the content that scrolls under the status bar: on the Today view the grey widget starts at CA row ~95, so its
 * top edge was shifted n pixels right inside the strip and not below it, and the left n columns got the middle pixels:
 * a dark step under the punch hole (owner photo 2026-10-27 19:39). A render-server screenshot (userland/screenshot
 * negroni-shot, logs/shots/shot1.png, 1125x2436) has the clock glyphs at CA x 93..186, y 53..84 (test-shot.png: y 54..84)
 * = panel rows 41..72 (fOffY 12). The band is panel rows 34..80 (7 rows margin), and in it only the left ear's box moves:
 * panel columns 50..228 (the clock at 71..164; the Today widget's left edge at 46 stays out; 228 = CA x 250, where the
 * iPhone X notch area starts, nothing of the left ear lies right of it) go n to the right, and the n columns it opens
 * get the n columns right of the box (228..228+n, the notch area: status bar background) instead of the middle of the
 * row. Content that scrolls under the status bar now moves only inside that box. The clean way is UIKit placing the time
 * itself (+[_UIStatusBarVisualProvider_Split1125 leadingCenteringOffset], 20H392 UIKitCore; needs a userland hook in
 * every process that draws a status bar): not done here. negronifb_clockband=0: the whole 0..negronifb_clockrows strip
 * and the half-row rotation as before.
 */
#define NEGRONI_FB_CLOCK_BAND_TOP         34
#define NEGRONI_FB_CLOCK_BAND_BOTTOM      80
#define NEGRONI_FB_CLOCK_BOX_LEFT         50
#define NEGRONI_FB_CLOCK_BOX_RIGHT        228
#define NEGRONI_SSPPS                     8
#define NEGRONI_CTLS                      6
#define SSPP_SRC_SIZE                     0x00
#define SSPP_SRC_XY                       0x08
#define SSPP_OUT_SIZE                     0x0c
#define SSPP_OUT_XY                       0x10
#define SSPP_SRC0_ADDR                    0x14
#define SSPP_SRC_YSTRIDE0                 0x24
#define SSPP_SRC_FORMAT                   0x30
#define SSPP_SRC_OP_MODE                  0x38
#define CTL_LAYER0                        0x00
#define CTL_TOP                           0x14
#define CTL_FLUSH                         0x18
#define CTL_INTF_ACTIVE                   0xf4
#define CTL_FETCH_PIPE_ACTIVE             0xfc
#define CTL_FLUSH_CTL                     (1u << 17)
#define CTL_INTF_DSI0                     (1u << 1)       /* INTF_1 (qcom,sde-intf-type "dp dsi dsi dp") */
/*
 * 0269: panel double buffering. Up to NEGRONI_DB_MAX panel-size buffers in the splash region: the
 * panel memory (ABL's, the console's) and the next ones after it, up to the 0268 DSI command
 * buffer (the last 16 KiB). Not with zero-copy (0234 uses the same space for its slots; its slots
 * and display surfaces also end at NEGRONI_DB_END now, whatever the page and row size).
 */
#define NEGRONI_DB_MAX                    3
#define NEGRONI_DB_END                    (NEGRONI_SPLASH_END - 0x4000ULL)
#define NEGRONI_DB_LATCH_TICKS            120     /* 1 s without the engine taking a flip: double buffering off */
enum { kNegroniDbFree = 0, kNegroniDbPending, kNegroniDbFlipped, kNegroniDbShown };


/*
 * 0259: the TE and the panel refresh. INTF_1 drives DSI0 (live.dts qcom,mdss_mdp@ae00000:
 * qcom,sde-intf-off <0x35000 0x36000 0x37000 0x38000>, qcom,sde-intf-type "dp dsi dsi dp",
 * qcom,sde-intf-size 0x2c4, qcom,sde-intf-tear-irq-off <0 0x36800 0x37800 0>). Register offsets:
 * display-drivers msm/sde/sde_hw_intf.c (INTF_TEAR_*), sde_hw_interrupts.c (MDP_INTF_TEAR_INTR_*).
 * The UEFI panel XML (Mu Panel_samsung_amb670yf08_1440_3216_dsc_cmd.xml) set DSIEnableAutoRefresh
 * True, DSIAutoRefreshFrameNumDiv 1, DSITECheckEnable True, DSITEUsingDedicatedTEPin True,
 * DSITEvSyncStartPos 2412, DSITEvSyncInitVal 2412, DSITEvSyncSelect 1: the tearcheck counter
 * restarts at 2412 on every TE pulse of the panel and counts lines of vsync_clk / vsync_count
 * (sde_encoder_phys_cmd_tearcheck_config: vsync_count = 19.2 MHz / (vtotal * fps)), and the
 * auto-refresh sends one frame per TE. INTF_TEAR_INT_COUNT_VAL = frame count << 16 | line.
 */
#define NEGRONI_INTF1_OFF                 0x36000UL
#define NEGRONI_INTF1_PA                  (NEGRONI_MDSS_PA + NEGRONI_INTF1_OFF)
#define NEGRONI_INTF1_LEN                 0x1000
#define INTF_FRAME_COUNT                  0x0ac
#define INTF_LINE_COUNT                   0x0b0
#define INTF_VSYNC_TIMESTAMP_CTRL         0x210
#define INTF_VSYNC_TIMESTAMP0             0x214
#define INTF_VSYNC_TIMESTAMP1             0x218
#define INTF_STATUS                       0x26c
#define INTF_TEAR_MDP_VSYNC_SEL           0x280
#define INTF_TEAR_TEAR_CHECK_EN           0x284
#define INTF_TEAR_SYNC_CONFIG_VSYNC       0x288   /* bit 20 TE pin, bit 19 counter enable, [18:0] vsync_count */
#define INTF_TEAR_SYNC_CONFIG_HEIGHT      0x28c
#define INTF_TEAR_SYNC_WRCOUNT            0x290
#define INTF_TEAR_VSYNC_INIT_VAL          0x294
#define INTF_TEAR_INT_COUNT_VAL           0x298
#define INTF_TEAR_SYNC_THRESH             0x29c
#define INTF_TEAR_START_POS               0x2a0
#define INTF_TEAR_RD_PTR_IRQ              0x2a4
#define INTF_TEAR_WR_PTR_IRQ              0x2a8
#define INTF_TEAR_LINE_COUNT              0x2b0
#define INTF_TEAR_AUTOREFRESH_CONFIG      0x2b4   /* bit 31 enable, [15:0] frames per refresh */
#define INTF_TEAR_INTR_STATUS             0x804   /* 0x36800 + MDP_INTF_TEAR_INTR_STATUS_OFF */
#define INTF_TEAR_INTR_CLEAR              0x808   /* 0268: bits 0 AUTOREFRESH_DONE 1 WR_PTR 2 RD_PTR 3 TE 4 TEAR */
#define NEGRONI_TE_VSYNC_CLK_HZ           19200000u
#define NEGRONI_TE_TARGET_DEFAULT         (-800)  /* tick 800 us before the next TE */
#define NEGRONI_TE_LOCK_US                500     /* |error| below this = locked */
#define NEGRONI_VRR_FPS_DEFAULT           10
#define NEGRONI_VRR_IDLE_MS_DEFAULT       3000
#define NEGRONI_VRR_AR_ON_1               (1u << 31 | 1u)
#define NEGRONI_VRR_OFF_WAIT_TICKS        60      /* display off waits this long for a running VRR set (500 ms) */
enum { kNegroniVrrActive = 0, kNegroniVrrGoingIdle, kNegroniVrrIdle, kNegroniVrrWaking };

/*
 * The panel's own refresh-rate commands, from the device tree of the booted Android (out/live.dts,
 * node qcom,mdss_dsi_panel_samsung_amb670yf08_fs_1440_3216_dsc_cmd, line 35551; FHD timings), in
 * the dsi_panel.c packet format. The on-command (line 35658) ends in the 120 Hz state (60 00,
 * B9[0x38]=B9[0x3a]=02, BD[0x14]=00); the UEFI init is the same panel XML.
 * 120 vs 60: B9[0x3a] 02->05, B9[0x38] 02->05, 60 00->01, BD[0x14] 00->01; the rest is identical.
 * Min fps (oplus_adfr.c dsi_panel_send_auto_minfps_dcs, the SDC "manual min fps" of the 120 Hz
 * timing): BD[0x14] = frames the panel holds each picture, 120 / (N + 1) Hz; oplus
 * OPLUS_ADFR_AUTO_MIN_FPS_*: 0 = 120, 1 = 60, 2 = 40, 3 = 30, 4 = 24, 5 = 20, 0x0b = 10, 0x77 = 1 Hz.
 */
/* out/live.dts line 35659: timing@fhd_sdc_120 qcom,mdss-dsi-timing-switch-command (721 bytes) */
static const uint8_t negroni_vrr_switch_120[721] = {
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x05, 0x2a, 0x00, 0x00, 0x04, 0x37,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x05, 0x2b, 0x00, 0x00, 0x09, 0x6b,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xc3, 0x89,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x24, 0xc3,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x12, 0xc3, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x3a, 0xc3,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x12, 0xc3, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x50, 0xc3,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x12, 0xc3, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x61, 0xc3,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x17, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xc0, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x31, 0xc5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x22, 0xc5, 0x29, 0x14, 0x00, 0x00, 0x00, 0x11, 0x10, 0x50, 0x05, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca,
	0x39, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xfc, 0x5a, 0x5a,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xb9, 0x00,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x02, 0x60,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0x60, 0x00,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf2, 0x00, 0x01,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xfc, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x22, 0xb9,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xb9, 0xa1, 0xb1,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x3a, 0xb9,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xb9, 0x02,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x26, 0xb9,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xb9, 0x00, 0x00,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x24, 0xb9,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xb9, 0x21,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x38, 0xb9,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xb9, 0x02,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x2a, 0xb9,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xb9, 0x00, 0x00,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xbd, 0x21,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x16, 0xf2,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf2, 0x1b, 0x50,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x08, 0xcb,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xcb, 0x24,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0x60, 0x00,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x10, 0xbd,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xbd, 0x00,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x16, 0xbd,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xbd, 0x77,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x14, 0xbd,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xbd, 0x00,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x63, 0xcb,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xcb, 0x08,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xbd, 0x23, 0x02,
	0x39, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
};
/* out/live.dts line 35834: timing@fhd_sdc_60 qcom,mdss-dsi-timing-switch-command (721 bytes) */
static const uint8_t negroni_vrr_switch_60[721] = {
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x05, 0x2a, 0x00, 0x00, 0x04, 0x37,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x05, 0x2b, 0x00, 0x00, 0x09, 0x6b,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xc3, 0x89,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x24, 0xc3,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x12, 0xc3, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x3a, 0xc3,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x12, 0xc3, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x50, 0xc3,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x12, 0xc3, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x61, 0xc3,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x17, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xc0, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x31, 0xc5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x22, 0xc5, 0x29, 0x14, 0x00, 0x00, 0x00, 0x11, 0x10, 0x50, 0x05, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca,
	0x39, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xfc, 0x5a, 0x5a,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xb9, 0x00,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x02, 0x60,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0x60, 0x00,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf2, 0x00, 0x01,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xfc, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x22, 0xb9,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xb9, 0xa1, 0xb1,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x3a, 0xb9,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xb9, 0x05,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x26, 0xb9,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xb9, 0x00, 0x00,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x24, 0xb9,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xb9, 0x21,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x38, 0xb9,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xb9, 0x05,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x2a, 0xb9,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xb9, 0x00, 0x00,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xbd, 0x21,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x16, 0xf2,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf2, 0x1b, 0x50,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x08, 0xcb,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xcb, 0x24,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0x60, 0x01,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x10, 0xbd,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xbd, 0x00,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x16, 0xbd,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xbd, 0x77,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x14, 0xbd,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xbd, 0x01,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x63, 0xcb,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xcb, 0x08,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xbd, 0x23, 0x02,
	0x39, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
};
/* out/live.dts line 35788: timing@fhd_sdc_90 qcom,mdss-dsi-timing-switch-command (652 bytes, 55 packets) */
static const uint8_t negroni_vrr_switch_90[652] = {
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x05, 0x2a, 0x00, 0x00, 0x04, 0x37,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x05, 0x2b, 0x00, 0x00, 0x09, 0x6b,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xc3, 0x89,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x24, 0xc3,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x12, 0xc3, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd, 0x00, 0xfd,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x3a, 0xc3,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x12, 0xc3, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0, 0x00, 0xb0,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x50, 0xc3,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x12, 0xc3, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43, 0x00, 0x43,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x61, 0xc3,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x17, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xc0, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe, 0x00, 0xfe,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x31, 0xc5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x22, 0xc5, 0x29, 0x14, 0x00, 0x00, 0x00, 0x11, 0x10, 0x50, 0x05, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca, 0x84, 0xca,
	0x39, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xfc, 0x5a, 0x5a,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xb9, 0x00,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x02, 0x60,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0x60, 0x00,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf2, 0x00, 0x01,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xfc, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x22, 0xb9,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xb9, 0xa1, 0xb1,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x3a, 0xb9,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xb9, 0x03,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x26, 0xb9,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xb9, 0x00, 0x00,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x24, 0xb9,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xb9, 0x21,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x38, 0xb9,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xb9, 0x03,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x2a, 0xb9,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xb9, 0x00, 0x00,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x16, 0xf2,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf2, 0x1b, 0x50,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x08, 0xcb,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xcb, 0xa4,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xbd, 0x21, 0x82,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0x60, 0x09,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x10, 0xbd,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xbd, 0x00,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
};

/* oplus_adfr.c: qcom,mdss-dsi-qsync-min-fps-0-command of timing@fhd_sdc_120 (line 35655), the
 * last byte of the BD write replaced by the hold count (SDC_MANUAL_MIN_FPS_CMD_OFFSET). */
static const uint8_t negroni_vrr_minfps_set[] = {
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x14, 0xbd,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xbd, 0x00,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
};
#define NEGRONI_VRR_MINFPS_EXT_OFF        29      /* the BD value byte above */

extern "C" int negroni_dsi_dcs_set(const uint8_t *set, uint32_t len, bool lp, uint32_t *sent);   /* NegroniBacklight.cpp */
extern "C" bool negroni_backlight_panel_ready(bool *lp);
extern "C" int negroni_dsi_dcs_write(const uint8_t *buf, uint32_t len, bool lp);

static const uint32_t negroni_sspp_off[NEGRONI_SSPPS] = {
	0x5000, 0x7000, 0x9000, 0xb000, 0x25000, 0x27000, 0x29000, 0x2b000,
};
static const uint8_t negroni_sspp_flush[NEGRONI_SSPPS] = { 0, 1, 2, 18, 11, 12, 24, 25 };
static const char *const negroni_sspp_name[NEGRONI_SSPPS] = {
	"VIG0", "VIG1", "VIG2", "VIG3", "DMA0", "DMA1", "DMA2", "DMA3",
};
static const uint32_t negroni_ctl_off[NEGRONI_CTLS] = { 0x16000, 0x17000, 0x18000, 0x19000, 0x1a000, 0x1b000 };

static inline uint32_t
negroni_dpu_rd(vm_offset_t a)
{
	return *(volatile uint32_t *)a;
}

static inline void
negroni_dpu_wr(vm_offset_t a, uint32_t v)
{
	*(volatile uint32_t *)a = v;
}

static uint32_t get32(const uint8_t *p, uint32_t off);

#define NEGRONI_FB_GPU_BUSY               8       /* surfaces held until their GPU copy is done */
#define NEGRONI_FB_GPU_WAIT_MS            50      /* longest the CPU path waits for the GPU */
#define NEGRONI_FB_GPU_COPY_WAIT_MS       8       /* 0254: the tick's wait for its own GPU copy (one period) */
#define NEGRONI_FB_GPU_GIVEUP_MS          500     /* 0254: shortest wait before a fence is given up */
#define NEGRONI_FB_GPU_STUCK_MS           2000    /* 0254: no fence written this long: the GPU hangs */
#define NEGRONI_FB_GIVEUP_LOGGED          8       /* 0254: surface ids logged once */

class IOMobileFramebufferUserClient;

class AppleCLCD : public IOMobileFramebuffer {
	OSDeclareDefaultStructors(AppleCLCD);

	IOWorkLoop         *fWorkLoop;
	IOTimerEventSource *fVsync;
	uint64_t            fVsyncCount;

	static void vsyncFired(OSObject *owner, IOTimerEventSource *sender);

public:
	uint64_t      fPhys;
	uint32_t      fWidth, fHeight, fRowBytes;
	uint32_t      fLogicalW, fLogicalH;     /* size reported to userland */
	int32_t       fOffX, fOffY;             /* logical origin of the panel */
	uintptr_t     fPixels;          /* kernel mapping of the panel memory (0269: of the buffer present() writes) */
	IOMemoryMap  *fMap;
	NegroniSurface *fSurface;         /* the panel memory as an IOSurface */
	IOLock       *fLock;            /* swaps and client list */
	OSArray      *fClients;
	/* 0400: the notification registrations made FB-global so they survive the
	 * user-client churn (backboardd closes the sel-72 client on retry).
	 */
	io_user_reference_t   fNotifFunc[8];       /* 0400: sel-72 callbacks, global */
	io_user_reference_t   fNotifRefcon[8];     /* 0400: sel-72 refcons, global */
	mach_port_t           fNotifPort;          /* 0400: the rnp port, global */
	uint32_t      fSwapID;
	bool          fConsolePaused;
	uint8_t       fPending[NEGRONI_FB_SWAP_REC_SIZE];     /* latest swap, not yet shown */
	bool          fDirty;
	uint32_t      fFlushTicks;    /* vsync ticks between panel copies */
	bool          fPowerOff;      /* RequestPowerChange(0) */
	uint32_t      fFadeStep;      /* off ticks done: 0 black, 1 backlight off, then slow ticks (0275) */
	uint64_t      fOffAt;         /* RequestPowerChange(0) time (0258: fade length in the log) */
	bool          fWakeKick;      /* 0382: RequestPowerChange(1) during a long off tick: the next tick now */
	bool          fStatQuiet;     /* 0382: dark and nothing happened: this second's lines are not printed */
	uint64_t      fStatPrintAt;   /* 0382: the last printed STAT line */
	void          wakeKick(void);
	/* GPU present (0231) */
	NegroniSurface *fPendHold[NEGRONI_FB_LAYERS];   /* held surfaces of fPending */
	bool          fPendGPU;       /* fPending is all GPU-rendered layers */
	uint32_t      fGpuFlushTicks; /* vsync ticks between GPU presents */
	struct {
		NegroniSurface *surface;    /* held and retained */
		uint32_t        fence;      /* the GPU copy that reads it */
	}             fBusy[NEGRONI_FB_GPU_BUSY];
	uint32_t      fLastGPUFence;  /* the newest GPU copy into the panel */
	uint32_t      fShiftFence;    /* 0256: the GPU copy of the top rows whose clock shift is still to do */
	bool          fShiftPending;
	uint64_t      fShiftDeferred, fShiftLate;      /* 0256: shifts put off / done by a later tick */
	uint32_t      fShiftLogged;
	/* 0267: present before the vsync notification, clock shift inside the copy (work loop only) */
	bool          fNotifyLate;    /* negronifb_notifylate (default 1): notify after the frame is queued */
	bool          fClockCopy;     /* negronifb_clockcopy (default 1): the copy writes the strip shifted */
	bool          fGpuBehind;     /* 0389: GPU copy into a back buffer behind newer GPU work (needs 0269 dbuf) */
	uint32_t      fStatBehind;    /* 0389: frames so copied this second (the CPU copy before) */
	uint64_t      fBehindFrames;
	/*
	 * 0398: IOMobileFramebuffer layers (negronifb_layers, default 1). A SwapEnd names only the layers
	 * it changes (+0x104; +0x108: those of them turned off); the others keep what they showed. The
	 * state below is that per-layer picture (under fLock); a frame of several layers is composed by
	 * the CPU, layer 0 at the bottom, premultiplied source-over (work loop: fLyrRow, fLyr*Logged).
	 */
	bool          fLayersKeep;
	uint32_t      fLyrId[NEGRONI_FB_LAYERS];      /* the surface id each layer shows (0: off) */
	uint8_t       fLyrA[NEGRONI_FB_LAYERS][16], fLyrB[NEGRONI_FB_LAYERS][16];     /* its source / display rects */
	uint32_t      fLyrFence[NEGRONI_FB_LAYERS];   /* its swap-time GPU fence (0254) */
	NegroniSurface *fLyrHold[NEGRONI_FB_LAYERS];  /* retained and held in use while the layer shows it */
	uint32_t     *fLyrRow;        /* one composed panel row */
	uint8_t      *fLyrKind;       /* per panel row: how compose() writes it (GPU from a layer, or the CPU) */
	IOMobileFramebufferUserClient *fLyrOwner;     /* the client whose swaps set the layers (compared only) */
	uint64_t      fComposedGPU;   /* composed frames with GPU copies of the clear / opaque row runs */
	uint32_t      fLyrRefused[8], fLyrRefusedN;   /* unsupported layer configurations already logged */
	uint64_t      fComposed;      /* frames composed from several layers */
	bool          composeFrame(const uint8_t *rec);
	bool          compose(const uint8_t *rec, const uint32_t *fences, NegroniSurface *const *held, uint32_t shiftPx,
	    bool *shifted, uint32_t *gpuFence);
	void          layersOwner(IOMobileFramebufferUserClient *client, bool closing);
	void          composeRefuse(uint32_t layer, NegroniSurface *s, uint32_t key, const char *why);
	void          layersMerge(const uint8_t *rec, uint8_t *out, uint32_t *fences, uint32_t *touched);
	void          layersReset(void);
	bool          fFinishPending; /* present() left its CPU drawing (shift, badges) to presentFinish() */
	bool          fFinishTop;     /* that frame rewrote the status bar's left ear */
	uint32_t      fFinishFence;   /* that frame's GPU copy */
	uint64_t      fClockCopyFrames, fClockCopyCPU;
	uint32_t      fClockCopyLogged;
	uint64_t      fGPUFrames, fCPUFrames;
	/* zero-copy scanout (0234); the fZC* pointers, fZCNext* and the swap ids under fLock */
	vm_offset_t   fMdss;
	bool          fZCReady;       /* layout as expected and negronifb_zerocopy=1 */
	bool          fZCActive;      /* the pipes fetch a framebuffer, not the panel memory */
	bool          fPendZC;        /* fPending is a zero-copy frame (fPendHold[0]) */
	bool          fZCNextValid;   /* a flush the engine has not taken yet (fZCNext NULL: the panel memory) */
	uint32_t      fZCPipes, fZCPipe[2], fZCFlush, fZCCtl;
	uint32_t      fZCAblXY[2], fZCAblStride[2], fZCAblAddr[2];    /* ABL's values: the panel memory */
	NegroniSurface *fZCShown;     /* on screen now (retained, held); NULL: the panel memory */
	NegroniSurface *fZCNext;      /* flushed, not taken yet (retained, held) */
	uint32_t      fZCNextID, fZCNextTicks;
	uint32_t      fEndedID, fPresentedID;   /* swap ids: the last SwapEnd, the last one shown */
	uint64_t      fZCFrames;
	/*
	 * 0269: panel double buffering (negronifb_dbuf). Work loop only; negroni_fb_panic reads fDbuf.
	 * A buffer is free, pending (a copy into it queued: fence, 0 = the CPU's, done), flipped (its
	 * address written to the pipes, the flush not taken yet) or shown. fPixels / fDrawPhys = the
	 * buffer present() writes (fDbDraw).
	 */
	bool          fZCLayoutOk;    /* 0234's probe: one or two pipes fetch the panel memory as expected */
	bool          fDbuf;
	uint32_t      fDbN;
	struct {
		uint64_t        phys;
		uintptr_t       pixels;
		NegroniSurface *surface;
		uint32_t        state, fence;
		uint64_t        seq;
	}             fDb[NEGRONI_DB_MAX];
	int32_t       fDbShown, fDbFlipped, fDbTarget, fDbDraw;
	uint64_t      fDbSeq, fDbFlipAt, fDbFlipsTotal;
	uint32_t      fDbFlipTicks, fDbLogged;
	uint64_t      fDrawPhys;
	uint32_t      fStatDbFlips, fStatDbWaits, fStatDbInPlace;
	uint64_t      fStatDbLatchMaxAbs;
	bool          fArPaused;      /* 0268: the backlight's wake paused the auto-refresh (no frame start) */
	/* per-second statistics (0252); counters written outside the work loop are atomic */
	bool          fStats;
	uint64_t      fStatLateAbs, fStatSecAbs;    /* 1.5 vsync periods, 1 s (absolute time) */
	uint64_t      fStatT0, fStatLastTick;
	uint32_t      fStatSwaps, fStatCPU, fStatGPU, fStatZC, fStatLate;
	uint64_t      fStatCopyAbs, fStatCopyMaxAbs;
	uint32_t      fStatWaits, fStatWaitTimeouts;
	uint64_t      fStatWaitAbs, fStatWaitMaxAbs;
	uint64_t      fRefreshTicks;  /* 0253: one vsync period in mach ticks (0: negronifb_carefresh=0) */
	uint32_t      fSwapWaitMs;    /* oc: negronifb_swapwait, longest SwapWait blocks for its frame (0: busy at once) */
	/* 0254: fixed-deadline vsync and fences the tick does not wait for (work loop only) */
	uint64_t      fTickAbs, fDeadline;      /* one period, the deadline of the tick now running */
	uint32_t      fPendFence, fPendFenceSurface;  /* the newest GPU fence of fPending's surfaces (under fLock) */
	uint32_t      fPendFences[NEGRONI_FB_LAYERS]; /* each layer's swap-time fence (0: not GPU-written) */
	uint8_t       fOld[NEGRONI_FB_SWAP_REC_SIZE];  /* an older copied frame that waits for its fence */
	NegroniSurface *fOldHold[NEGRONI_FB_LAYERS];
	bool          fOldValid;
	uint32_t      fOldFence, fOldFenceSurface, fOldFences[NEGRONI_FB_LAYERS];
	uint32_t      fWaitFence;     /* the oldest fence the tick is waiting for (0: none) */
	uint64_t      fWaitT0;        /* when the tick first saw it */
	uint32_t      fWaitCloses;    /* NegroniGPUClientCloses() then */
	uint64_t      fGiveUpAbs, fStuckAbs;      /* NEGRONI_FB_GPU_GIVEUP_MS, NEGRONI_FB_GPU_STUCK_MS */
	uint32_t      fSeenCompleted; /* the GPU's completed fence at the last tick */
	uint64_t      fMovedT0;       /* when it last moved (or a wait began) */
	uint32_t      fGaveUpFence;   /* given up: it and every fence before it */
	uint32_t      fGaveUpLogged[NEGRONI_FB_GIVEUP_LOGGED], fGaveUpLogN;
	uint32_t      fStatSkips, fStatGaveUp;

	/* 0259: TE-locked tick (negronifb_te) and idle refresh switching (negronifb_vrr); work loop unless noted */
	vm_offset_t   fIntf;          /* INTF_1 registers (0: not mapped) */
	uint32_t      fTeMode;        /* negronifb_te (0 off, 1 lock, 2 lock + vsync timestamps) */
	uint32_t      fTeInit;        /* INTF_TEAR_VSYNC_INIT_VAL: the counter after a TE */
	uint32_t      fTeLineNs;      /* one tearcheck line, ns (vsync_count / 19.2 MHz) */
	int32_t       fTeTarget;      /* negronifb_te_off: wanted tick phase after the TE, us (< 0: before the next) */
	bool          fTeSeen;
	bool          fTeIrqSeen, fTeIrqLogged;   /* 0389: TE count and stamp from the rd_ptr interrupt (0295) */
	uint32_t      fTeIrqC0, fTeIrqLast;
	uint64_t      fTeIrqT0;
	uint32_t      fTeLastFrame, fTeStopped, fTeFrames;
	uint64_t      fTeFirstAbs;    /* period measurement window */
	uint32_t      fTeFirstFrame, fTePeriodUs;
	int32_t       fTePhaseUs, fTeErrUs, fTeAdjUs;
	int64_t       fTeAdjAbs;      /* the next deadline moves by this (rearm) */
	uint32_t      fTeLocked, fTeSamples, fTeNoSample;
	int64_t       fTeErrSum;
	int32_t       fTeErrMax;
	uint64_t      fTeTs;          /* last INTF_VSYNC_TIMESTAMP (negronifb_te=2) */
	uint64_t      fTickNominalAbs;    /* the tick period when the TE measurement is not used */
	uint32_t      fVrrMode;       /* negronifb_vrr: 0 off, 1 min-fps + autorefresh divider, 2 60/90 Hz timing, 3 divider only */
	uint32_t      fVrrFps, fVrrExt, fVrrDiv;      /* idle rate, BD[0x14] hold count, autorefresh frames */
	bool          fVrrHS;         /* negronifb_vrr_hs: DCS in high-speed mode */
	uint64_t      fVrrIdleAbs;    /* negronifb_vrr_ms without a swap */
	uint32_t      fVrrState;      /* kNegroniVrr*, under fLock */
	uint64_t      fLastSwapAbs;   /* under fLock */
	thread_call_t fVrrCall;
	uint64_t      fVrrIdleAt, fVrrIdleTotalAbs;
	uint32_t      fVrrIdleCount, fVrrDcsErrors;
	bool          fVrrApplied;    /* the panel is in the idle configuration (thread call only) */
	bool          fVrrBusy;       /* thread call running (under fLock) */
	bool          fVrrDisabled;   /* a switch failed: no more idle periods this boot (under fLock) */
	uint32_t      fVrrOffWait;    /* display-off ticks spent waiting for a running VRR set */
	vm_offset_t   fIntfWake;      /* 0268: INTF_1 for the wake check when neither fIntf nor fMdss is mapped */

	void teInit(void);
	void teTick(uint64_t now);
	void teLog(void);
	void vrrTick(uint64_t now);
	void vrrWakeLocked(void);
	void vrrWork(void);
	void vrrSetRate(uint32_t fps);
	void publishModes(void);        /* 0364 */
	static void vrrCall(thread_call_param_t p0, thread_call_param_t p1);
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	void statTick(uint64_t now);
	void rearm(IOTimerEventSource *sender);
	bool fenceGone(uint32_t fence);
	bool fencePassed(uint32_t fence, uint32_t surface, bool *gaveUp);
	void addClient(IOMobileFramebufferUserClient *client);
	IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
	    IOUserClient **handler) APPLE_KEXT_OVERRIDE;
	void removeClient(IOMobileFramebufferUserClient *client);
	void swap(const uint8_t *rec);
	uint32_t present(const uint8_t *rec, NegroniSurface *const *held, const uint32_t *fences);
	void releaseBusy(bool all);
	void keepBusy(NegroniSurface **held, uint32_t fence);
	void zeroCopyInit(void);
	NegroniSurface *zeroCopySurface(const uint8_t *rec);
	bool zeroCopyLatched(void);
	void zeroCopyRetire(bool tick);
	void zeroCopyUnshow(NegroniSurface *s);
	void zeroCopyShiftClock(NegroniSurface *s, uintptr_t k, bool gpu);
	void shiftTick(void);
	void presentFinish(void);
	void notifyVsync(const uint64_t *values);
	void zeroCopyRestore(void);
	void zeroCopyStop(bool now);
	void flip(NegroniSurface *s, uint32_t id);
	void dbufInit(void);
	bool dbufTarget(const uint8_t *rec);
	void dbufQueued(uint32_t fence);
	void dbufTick(bool tick);
	void dbufFlip(int32_t i);
	void dbufPark(void);
	void dbufOff(const char *why);
	bool dbufAnyPending(void);
	IOReturn swapWait(uint32_t id);
};

static AppleCLCD *negroni_fb_zc;          /* for the panic hook (negroni_fb_panic) */
static AppleCLCD *negroni_fb_main;        /* 0268: for the backlight's wake (negroni_fb_te_check) */

OSDefineMetaClassAndStructors(AppleCLCD, IOMobileFramebuffer);

class IOMobileFramebufferUserClient : public IOUserClient {
	OSDeclareDefaultStructors(IOMobileFramebufferUserClient);

public:
	AppleCLCD          *fFB;
	task_t              fTask;
	uint32_t        fPortType = 0xffffffff;
	IOSharedDataQueue *fFrameInfoQueue;
	IOMemoryMap *fFrameInfoMap;         /* 0390x: the queue's user mapping (kept) */   /* 0390u: the FrameInfo Shq */
	/* 0390d: a pending async method to complete on the tick */
	io_user_reference_t fAsyncRef[8];
	uint32_t        fAsyncRefCount;
	bool            fAsyncPending;
	mach_port_t         fPort;
	io_user_reference_t fFunc[NEGRONI_FB_NOTIFY_TYPES];
	io_user_reference_t fRefcon[NEGRONI_FB_NOTIFY_TYPES];

	bool initWithTask(task_t owningTask, void *securityID, UInt32 type) APPLE_KEXT_OVERRIDE;
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOReturn registerNotificationPort(mach_port_t port, UInt32 type,
	    io_user_reference_t refCon) APPLE_KEXT_OVERRIDE;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target,
	    void *reference) APPLE_KEXT_OVERRIDE;
	void notify(uint32_t type, const uint64_t *values, uint32_t count);
	void completeAsync(const uint64_t *values, uint32_t count);   /* 0390d */
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
		IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;   /* 0390n */
};

OSDefineMetaClassAndStructors(IOMobileFramebufferUserClient, IOUserClient);

/*
 * Display pipe requirements (patch 0388, boot-arg negronifb_pipedict, default 1).
 * Two readers in the 20H392 dyld shared cache, both on this service:
 *  - VideoToolbox FigGetAlignmentForIOSurfaceOutputToDisplayService (image-queue sinks: camera
 *    preview, AVPlayer, AVSampleBufferDisplayLayer) calls CFDictionaryGetValue on
 *    "DisplayPipePlaneBaseAlignment" without a type check ("PlaneBaseAlignmentLinear") and on
 *    "DisplayPipeStrideRequirements" ("StrideLinearHorizontal"). A plain number there throws
 *    -[__NSCFNumber objectForKey:]. A missing property gives 64 for both.
 *  - QuartzCore CA::WindowServer::AppleDisplay::AppleDisplay takes both only when they are a
 *    CFDictionary: PlaneBaseAlignmentLinear, StrideLinearHorizontal, StrideLinearVertical;
 *    its defaults are 64, 64 and 1. It ignored the old number.
 * So we publish dictionaries with the same values as the defaults (64, 64, 1): VideoToolbox
 * stops throwing and nothing else changes. Self-check: read both back; if one is wrong or a
 * dictionary cannot be made, remove both (the readers then use the same defaults) and log why.
 * negronifb_pipedict=0 restores the old number 64 (kill switch).
 */
#define NEGRONI_FB_PLANE_ALIGN   64
#define NEGRONI_FB_STRIDE_H      64
#define NEGRONI_FB_STRIDE_V      1

static bool
negroni_fb_dict_number_is(IOService *fb, const char *prop, const char *key, uint32_t want)
{
	OSDictionary *d = OSDynamicCast(OSDictionary, fb->getProperty(prop));
	OSNumber *n = (d != NULL) ? OSDynamicCast(OSNumber, d->getObject(key)) : NULL;
	return n != NULL && n->unsigned32BitValue() == want;
}

static void
negroni_fb_publish_pipe_reqs(IOService *fb)
{
	uint32_t pipedict = 1;
	const char *why = NULL;

	PE_parse_boot_argn("negronifb_pipedict", &pipedict, sizeof(pipedict));
	if (pipedict == 0) {
		fb->setProperty("DisplayPipePlaneBaseAlignment", 64ULL, 32);
		IOLog("NEGRONI FB: display pipe: off (negronifb_pipedict=0): DisplayPipePlaneBaseAlignment is the number 64 "
		    "(VideoToolbox image-queue sinks throw)\n");
		return;
	}

	OSDictionary *align = OSDictionary::withCapacity(1);
	OSDictionary *stride = OSDictionary::withCapacity(2);
	OSNumber *a = OSNumber::withNumber((unsigned long long)NEGRONI_FB_PLANE_ALIGN, 32);
	OSNumber *h = OSNumber::withNumber((unsigned long long)NEGRONI_FB_STRIDE_H, 32);
	OSNumber *v = OSNumber::withNumber((unsigned long long)NEGRONI_FB_STRIDE_V, 32);

	if (align == NULL || stride == NULL || a == NULL || h == NULL || v == NULL) {
		why = "no memory";
	} else if (!align->setObject("PlaneBaseAlignmentLinear", a) ||
	    !stride->setObject("StrideLinearHorizontal", h) ||
	    !stride->setObject("StrideLinearVertical", v)) {
		why = "dictionary setObject failed";
	} else if (!fb->setProperty("DisplayPipePlaneBaseAlignment", align) ||
	    !fb->setProperty("DisplayPipeStrideRequirements", stride)) {
		why = "setProperty failed";
	} else if (!negroni_fb_dict_number_is(fb, "DisplayPipePlaneBaseAlignment", "PlaneBaseAlignmentLinear", NEGRONI_FB_PLANE_ALIGN) ||
	    !negroni_fb_dict_number_is(fb, "DisplayPipeStrideRequirements", "StrideLinearHorizontal", NEGRONI_FB_STRIDE_H) ||
	    !negroni_fb_dict_number_is(fb, "DisplayPipeStrideRequirements", "StrideLinearVertical", NEGRONI_FB_STRIDE_V)) {
		why = "read-back check failed";
	}
	OSSafeReleaseNULL(align);
	OSSafeReleaseNULL(stride);
	OSSafeReleaseNULL(a);
	OSSafeReleaseNULL(h);
	OSSafeReleaseNULL(v);

	if (why != NULL) {
		fb->removeProperty("DisplayPipePlaneBaseAlignment");
		fb->removeProperty("DisplayPipeStrideRequirements");
		IOLog("NEGRONI FB: display pipe: off: %s; properties removed (readers use their defaults 64/64/1)\n", why);
		return;
	}
	IOLog("NEGRONI FB: display pipe: DisplayPipePlaneBaseAlignment {PlaneBaseAlignmentLinear=%u}, "
	    "DisplayPipeStrideRequirements {StrideLinearHorizontal=%u, StrideLinearVertical=%u}\n",
	    NEGRONI_FB_PLANE_ALIGN, NEGRONI_FB_STRIDE_H, NEGRONI_FB_STRIDE_V);
}

bool
AppleCLCD::start(IOService *provider)
{
	PE_Video video;

	if (!IOService::start(provider)) {
		return false;
	}
	PE_current_console(&video);
	fPhys = video.v_baseAddr;
	fWidth = (uint32_t)video.v_width;
	fHeight = (uint32_t)video.v_height;
	fRowBytes = (uint32_t)video.v_rowBytes;
	if (fPhys == 0 || fWidth == 0 || fHeight == 0 || fRowBytes < fWidth * 4) {
		IOLog("NEGRONI FB: no boot framebuffer\n");
		return false;
	}
	int native = 0;
	PE_parse_boot_argn("negronifb_native", &native, sizeof(native));
	fLogicalW = fWidth;
	fLogicalH = fHeight;
	if (!native && fWidth <= NEGRONI_FB_LOGICAL_W && fHeight <= NEGRONI_FB_LOGICAL_H) {
		fLogicalW = NEGRONI_FB_LOGICAL_W;
		fLogicalH = NEGRONI_FB_LOGICAL_H;
	}
	fOffX = (int32_t)(fLogicalW - fWidth) / 2;
	fOffY = (int32_t)(fLogicalH - fHeight) / 2;
	/* negronifb_shift=N: move the picture N panel pixels down, so the status bar (the clock in
	 * the top-left ear) clears the punch-hole camera; the bottom rows are cut instead. */
	int shift = 0;
	PE_parse_boot_argn("negronifb_shift", &shift, sizeof(shift));
	if (shift > 0 && shift < 300) {
		fOffY -= shift;
	}
	fLock = IOLockAlloc();
	fClients = OSArray::withCapacity(4);
	fSurface = negroni_surface_create_physical(fPhys, fWidth, fHeight, fRowBytes, NEGRONI_FB_FORMAT_BGRA);
	fPixels = fSurface != NULL ? fSurface->kernelAddress() : 0;
	fWorkLoop = IOWorkLoop::workLoop();
	if (fLock == NULL || fClients == NULL || fPixels == 0 || fWorkLoop == NULL) {
		IOLog("NEGRONI FB: setup failed\n");
		OSSafeReleaseNULL(fSurface);    /* stays published: also held by the table */
		OSSafeReleaseNULL(fWorkLoop);
		return false;
	}
	fVsync = IOTimerEventSource::timerEventSource(this, &AppleCLCD::vsyncFired);
	if (fVsync == NULL || fWorkLoop->addEventSource(fVsync) != kIOReturnSuccess) {
		IOLog("NEGRONI FB: no vsync timer\n");
		return false;
	}
	uint32_t hz = 10;
	PE_parse_boot_argn("negronifb_hz", &hz, sizeof(hz));
	fFlushTicks = (hz == 0 || hz >= 1000000u / NEGRONI_FB_VSYNC_US) ? 1 : (1000000u / NEGRONI_FB_VSYNC_US) / hz;
	/* GPU frames: every vsync tick (the panel rate) unless negronifb_gpuhz asks for fewer */
	uint32_t gpuhz = 1000000u / NEGRONI_FB_VSYNC_US;
	PE_parse_boot_argn("negronifb_gpuhz", &gpuhz, sizeof(gpuhz));
	fGpuFlushTicks = (gpuhz == 0 || gpuhz >= 1000000u / NEGRONI_FB_VSYNC_US) ? 1 : (1000000u / NEGRONI_FB_VSYNC_US) / gpuhz;
	uint32_t stats = 1;
	PE_parse_boot_argn("negronifb_stats", &stats, sizeof(stats));
	fStats = stats != 0;
	PE_parse_boot_argn("negronifb_offtick_ms", &negroni_fb_offtick_ms, sizeof(negroni_fb_offtick_ms));
	PE_parse_boot_argn("negronifb_offnotify", &negroni_fb_offnotify, sizeof(negroni_fb_offnotify));
	PE_parse_boot_argn("negronifb_offstat_s", &negroni_fb_offstat_s, sizeof(negroni_fb_offstat_s));
	PE_parse_boot_argn("negronifb_asleep", &negroni_fb_asleep_on, sizeof(negroni_fb_asleep_on));
	if (negroni_fb_offtick_ms < 100) {
		negroni_fb_offtick_ms = 100;
	} else if (negroni_fb_offtick_ms > 2000) {
		negroni_fb_offtick_ms = 2000;
	}
	IOLog("NEGRONI FB: 0382 dark: tick %u ms after %u ms, vsync notifications %s, idle lines every %u s, "
	    "dark flag %s (negronifb_offtick_ms/_offnotify/_offstat_s/_asleep)\n", negroni_fb_offtick_ms, NEGRONI_FB_OFF_SLOW_MS,
	    negroni_fb_offnotify ? "on" : "off", negroni_fb_offstat_s, negroni_fb_asleep_on ? "on" : "off");
	nanoseconds_to_absolutetime((uint64_t)NEGRONI_FB_VSYNC_US * 500ull, &fStatLateAbs);
	nanoseconds_to_absolutetime(1000000000ull, &fStatSecAbs);
	nanoseconds_to_absolutetime((uint64_t)NEGRONI_FB_VSYNC_US * 1000ull, &fTickAbs);
	nanoseconds_to_absolutetime((uint64_t)NEGRONI_FB_GPU_GIVEUP_MS * 1000000ull, &fGiveUpAbs);
	nanoseconds_to_absolutetime((uint64_t)NEGRONI_FB_GPU_STUCK_MS * 1000000ull, &fStuckAbs);
	uint32_t notifyLate = 1, clockCopy = 1;
	PE_parse_boot_argn("negronifb_notifylate", &notifyLate, sizeof(notifyLate));
	PE_parse_boot_argn("negronifb_clockcopy", &clockCopy, sizeof(clockCopy));
	fNotifyLate = notifyLate != 0;
	fClockCopy = clockCopy != 0;
	IOLog("NEGRONI FB: 0267 vsync notification %s, clock shift %s\n",
	    fNotifyLate ? "after the frame is queued (negronifb_notifylate=1)" : "before the copy (negronifb_notifylate=0)",
	    fClockCopy ? "inside the copy (negronifb_clockcopy=1)" : "after the copy on the CPU (negronifb_clockcopy=0, 0256)");
	fDeadline = mach_absolute_time() + fTickAbs;
	fVsync->wakeAtTime(fDeadline);
	fTickNominalAbs = fTickAbs;
	zeroCopyInit();
	dbufInit();
	{
		/*
		 * 0389: a GPU-written layer whose surface newer GPU work already lists ("behind", 0254) was copied by the
		 * CPU on the vsync tick: 10 MB at 4-7 ms [V usblog-20261027-171256.txt: copy max 4711 us mean and late ticks
		 * 2.4/s in the 242 seconds with >= 40 swaps; cpu 3.5 frames/s there], and the vsync notification (0267: after
		 * the frame) waited for it, so CoreAnimation started its next frame 4-7 ms late. With the panel double buffer
		 * the 2D copy goes into a back buffer instead (queued behind that newer work on the in-order ring) and the
		 * buffer is flipped only when the copy's fence is done: no CPU copy, no tear. Self-check: needs 0269 on and
		 * the GPU present ready (per frame); else the CPU copy as before. negronifb_gpubehind=0: off.
		 */
		uint32_t behind = 1;
		PE_parse_boot_argn("negronifb_gpubehind", &behind, sizeof(behind));
		fGpuBehind = behind != 0 && fDbuf;
		IOLog("NEGRONI FB: 0389 GPU copy behind newer GPU work %s\n", fGpuBehind ? "on (into a back buffer)" :
		    behind == 0 ? "off (negronifb_gpubehind=0)" : "off: needs the panel double buffer (0269, negronifb_dbuf=1)");
	}
	{
		/*
		 * 0398: CoreAnimation "detaches" a full-screen opaque layer (Maps' VectorKit CAMetalLayer) onto its own
		 * IOMFB layer: the app's drawable on layer 0, backboardd's framebuffer with a clear hole over it on layer
		 * 1 (QuartzCore 20H392 IOMFBDisplay::detach_layer / finish_update), and swaps only the layer that
		 * changed. One layer at a time, as copied before, put the framebuffer's clear hole (black) or the map
		 * without the UI on the panel. Self-check: one panel row (and one byte per row) of memory for the composition.
		 * negronifb_layers=0: off (each swap's own layers, copied in order, as before).
		 */
		uint32_t layers = 1;
		PE_parse_boot_argn("negronifb_layers", &layers, sizeof(layers));
		fLyrRow = layers != 0 ? (uint32_t *)IOMallocData((vm_size_t)fWidth * 4) : NULL;
		fLyrKind = fLyrRow != NULL ? (uint8_t *)IOMallocData((vm_size_t)fHeight) : NULL;
		fLayersKeep = fLyrRow != NULL && fLyrKind != NULL;
		IOLog("NEGRONI FB: 0398 IOMFB layers %s\n", fLayersKeep ? "on (kept across swaps, several composed: mixed rows by the CPU, clear or opaque runs by the GPU)" :
		    layers == 0 ? "off (negronifb_layers=0)" : "off: no memory for a panel row");
	}
	teInit();
	if (fIntf == 0 && fMdss == 0) {
		/* 0268: the wake check reads the TE counter (negroni_fb_te_check) */
		fIntfWake = ml_io_map_unmappable(NEGRONI_INTF1_PA, NEGRONI_INTF1_LEN, NEGRONI_WIMG_IO);
	}
	negroni_fb_main = this;

	setProperty(kIOUserClientClassKey, "IOMobileFramebufferUserClient");
	setProperty("external", false);
	{
		int quiet = 0;
		PE_parse_boot_argn("negronifb_noconsole", &quiet, sizeof(quiet));
		if (quiet != 0) {
			negroni_console_muted = 1;   /* oc: before the first frame */
		}
	}
	negroni_fb_publish_pipe_reqs(this);     /* 0388: dictionaries, as VideoToolbox and QuartzCore read them */
	uint32_t carefresh = 1;
	PE_parse_boot_argn("negronifb_carefresh", &carefresh, sizeof(carefresh));
	uint32_t swapwait_ms = 50;        /* oc: negronifb_swapwait (ms); 0 = the 0254 busy-at-once answer */
	PE_parse_boot_argn("negronifb_swapwait", &swapwait_ms, sizeof(swapwait_ms));
	fSwapWaitMs = swapwait_ms;
	if (carefresh != 0) {
		uint64_t ticks;
		nanoseconds_to_absolutetime((uint64_t)NEGRONI_FB_VSYNC_US * 1000ull, &ticks);
		uint32_t castep = 0;            /* oc: negronifb_castep: publish this raw step (mach ticks) */
		PE_parse_boot_argn("negronifb_castep", &castep, sizeof(castep));
		if (castep != 0) {
			ticks = (uint64_t)castep;
		}
		OSDictionary *refresh = OSDictionary::withCapacity(2);
		OSNumber *step = OSNumber::withNumber(ticks, 64);
		OSNumber *min = OSNumber::withNumber(1ULL, 32);
		if (refresh != NULL && step != NULL && min != NULL) {
			refresh->setObject("displayRefreshStepMachTime", step);
			refresh->setObject("displayMinRefreshInterval", min);
			setProperty("IOMFBDisplayRefresh", refresh);
			fRefreshTicks = ticks;
			IOLog("NEGRONI FB: IOMFBDisplayRefresh step %llu ticks (%u us)\n", ticks, NEGRONI_FB_VSYNC_US);
		} else {
			IOLog("NEGRONI FB: IOMFBDisplayRefresh not set (no memory)\n");
		}
		OSSafeReleaseNULL(refresh);
		OSSafeReleaseNULL(step);
		OSSafeReleaseNULL(min);
	}
	publishModes();                 /* 0364: TimingElements / ColorElements */
	setProperty("AnnibaleWaitsForGPU", kOSBooleanTrue);
	setName("disp0");
	registerService();
	{
		vm_offset_t occ = ml_io_map_unmappable(0x0af00000ul, 0x10000ul, 0x7);
		if (occ != 0) {
			volatile uint32_t *ahb = (volatile uint32_t *)(occ + 0x80a4);
			uint32_t av = *ahb;
			if (av & 0x80000000u) {
				*ahb = av | 1u;
				for (int ai = 0; ai < 200 && (*ahb & 0x80000000u); ai++) {
					IODelay(10);
				}
			}
			IOLog("NEGRONI FB AHB: 0x%08x -> 0x%08x (%s)\n", av, *ahb, (*ahb & 0x80000000u) ? "still off" : "on");
			ml_io_unmap(occ, 0x10000ul);
		}
	}
	negroni_backlight_attach(this);
	negroni_dsi_esd_start();        /* 0293: negronifb_esd (bsd/dev/negroni_dsi.c) */
	negroni_dpu_start(fMdss, fZCCtl);       /* 0295/0296: bsd/dev/negroni_dpu.c (TE interrupt, power) */
	{
		ndpu_power_probe();
	}
	IOLog("NEGRONI FB: AppleCLCD %ux%u stride %u at 0x%llx, default surface %u, presented as %ux%u\n",
	    fWidth, fHeight, fRowBytes, fPhys, fSurface->id, fLogicalW, fLogicalH);
	return true;
}

void
AppleCLCD::vsyncFired(OSObject *owner, IOTimerEventSource *sender)
{
	AppleCLCD *fb = (AppleCLCD *)owner;
	uint64_t now = mach_absolute_time();
	uint64_t count = ++fb->fVsyncCount;

	if (fb->fStats) {
		fb->statTick(now);
	}
	if (fb->fTeMode != 0 && !fb->fPowerOff) {
		fb->teTick(now);        /* 0259: where is the panel's TE relative to this tick */
	}
	/* 0295/0296 (bsd/dev/negroni_dpu.c): TE interrupt upkeep; negronifb_idle=2 kicks and idle entry */
	negroni_dpu_tick(now, fb->fLastSwapAbs, fb->fPresentedID, NegroniGPUFenceDone(fb->fLastGPUFence), fb->fPowerOff);
	fb->zeroCopyRetire(true);       /* the engine took the last flip: the frame before goes back */
	fb->shiftTick();                /* 0256: a clock shift left over from a slow GPU copy */
	fb->dbufTick(true);             /* 0269: a taken flip; the newest finished copy to the pipes */
	uint64_t values[6] = {
		(uint32_t)count, (uint32_t)(count >> 32),
		(uint32_t)now, (uint32_t)(now >> 32),
		(uint32_t)fb->fRefreshTicks, (uint32_t)(fb->fRefreshTicks >> 32),     /* 0253: interval (0: off) */
	};

	/* 0390d: complete the pending async method calls (wake port + reference as the
	 * caller gave them: the message is exactly the completion userland waits for) */
	for (unsigned int i = 0; i < fb->fClients->getCount(); i++) {
		IOMobileFramebufferUserClient *client =
			(IOMobileFramebufferUserClient *)fb->fClients->getObject(i);
		if (client->fAsyncPending) {
			client->completeAsync(values, 6);
		}
	}
	IOLockLock(fb->fLock);
	/*
	 * 0267: with the display on, the notification goes out after this tick's frame is queued and
	 * its swap id published (end of this handler): CoreAnimation wakes on it and asks SwapWait for
	 * that id at once; before, the id moved only after the copy and its 2.4 ms (max 8 ms) wait for
	 * the clock shift, so CoreAnimation's 1 ms SwapWait retry ran out and it skipped the heartbeat.
	 */
	bool notifyLate = fb->fNotifyLate && !fb->fPowerOff;
	/* 0382: negronifb_offnotify=0: no vsync notifications once dark (fade step 2 on) */
	bool notifyOff = fb->fPowerOff && fb->fFadeStep >= 2 && negroni_fb_offnotify == 0;
	for (unsigned int i = 0; !notifyLate && !notifyOff && i < fb->fClients->getCount(); i++) {
		IOMobileFramebufferUserClient *client =
		    (IOMobileFramebufferUserClient *)fb->fClients->getObject(i);
		client->notify(NEGRONI_FB_NOTIFY_VSYNC, values, 6);
		/* 0412: the legacy FrameInfo async channel (sel 72 / rnp type 3) is NOT
			* sent from here.  notify(3) sends an async message to the client's
			* registered callback; when the display powered off and this early loop
			* ran, backboardd died at __platform_strlen+4 (boot 454) and the kernel
			* panicked on the port right count.  FrameInfo travels on the shared data
			* queue enqueued in notifyVsync; this loop only sends the vsync type. */
	}
	fb->vrrTick(now);               /* 0259: idle long enough: lower the panel refresh */
	if (fb->fPowerOff) {
		/*
		 * 0275: off in two ticks. The panel memory is mapped write-combined
		 * (NegroniSurface::kernelAddress, kIOMapWriteCombineCache): every read of it
		 * is an uncached bus read, so the 0251 fade (7 ticks, each a read-modify-write
		 * pass over 2.6 M pixels) took about 1 s per tick with the work loop blocked
		 * ("fade 7055 ms", "late ticks 136" and "swaps/s 0" each second, backboardd
		 * spinning in SwapWait, log of 2026-10-26). Now tick 0 lets the GPU's copy
		 * land, releases the surfaces, stops the zero-copy flip and writes black
		 * (stores only); tick 1 hands over to the backlight (DBV 0, DCS sleep, 0258).
		 * The visible fade is the backlight's DBV step. A RequestPowerChange(1) in
		 * between resets fFadeStep (fDirty: the next tick redraws the frame).
		 */
		uint32_t step = fb->fFadeStep;
		if (step <= 1) {
			fb->fFadeStep = step + 1;
		}
		IOLockUnlock(fb->fLock);
		if (step == 0) {
			/* a GPU copy still on its way would paint over the black */
			NegroniGPUFenceWait(fb->fLastGPUFence, NEGRONI_FB_GPU_WAIT_MS);
			fb->releaseBusy(false);
		}
		fb->zeroCopyStop(true);         /* the dark panel is the panel memory */
		if (step == 0) {
			uint64_t t0 = mach_absolute_time(), ns;
			uint32_t words = fb->fWidth / 2;        /* 8-byte stores, even width (1080) */
			for (uint32_t y = 0; y < fb->fHeight; y++) {
				volatile uint64_t *row = (volatile uint64_t *)(fb->fPixels + (uint64_t)y * fb->fRowBytes);
				for (uint32_t x = 0; x < words; x++) {
					row[x] = 0;
				}
			}
			absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
			IOLog("NEGRONI FB: display off: black in %u us\n", (uint32_t)(ns / NSEC_PER_USEC));
		} else if (step == 1) {
			/*
			 * 0258: the panel is black; now DBV 0 and the DCS sleep (backlight work
			 * loop). Under fLock: a RequestPowerChange(1) after the unlock above must
			 * not be followed by a late "off" (it calls display_on under fLock too).
			 */
			uint64_t ns;
			absolutetime_to_nanoseconds(mach_absolute_time() - fb->fOffAt, &ns);
			uint32_t ms = (uint32_t)(ns / NSEC_PER_MSEC);
			bool none = false, vrrRunning;
			IOLockLock(fb->fLock);
			/*
			 * 0259: a VRR command set (thread call) still on its way: the 0258 sleep DCS
			 * must not land inside it. Wait at most NEGRONI_VRR_OFF_WAIT_TICKS ticks.
			 */
			vrrRunning = fb->fVrrBusy;
			if (vrrRunning && fb->fVrrOffWait < NEGRONI_VRR_OFF_WAIT_TICKS) {
				fb->fVrrOffWait++;
				fb->fFadeStep = 1;      /* this step again next tick */
				IOLockUnlock(fb->fLock);
				fb->rearm(sender);
				return;
			}
			if (fb->fPowerOff) {
				none = !negroni_backlight_display_off(ms);
			}
			IOLockUnlock(fb->fLock);
			if (none) {
				IOLog("NEGRONI FB: display off (fade %u ms, DCS sleep skipped: no backlight service)\n", ms);
			}
			if (vrrRunning) {
				IOLog("NEGRONI FB: display off: VRR set still running after %u ticks\n", fb->fVrrOffWait);
			}
		} else {
			/* 0258: dark and idle: a slow tick (NEGRONI_FB_OFF_TICKS periods, 100 ms) until the wake */
			uint64_t ticks = NEGRONI_FB_OFF_TICKS, slowAbs;
			nanoseconds_to_absolutetime((uint64_t)NEGRONI_FB_OFF_SLOW_MS * NSEC_PER_MSEC, &slowAbs);
			/*
			 * 0382: under fLock and only while still off. Review: a store after the unlock above could
			 * land after a RequestPowerChange(1) cleared the flag and leave it at 1 with the display on.
			 */
			IOLockLock(fb->fLock);
			if (fb->fPowerOff && negroni_fb_asleep_on) {
				__atomic_store_n(&negroni_display_asleep, 1, __ATOMIC_RELEASE);
			}
			IOLockUnlock(fb->fLock);
			if (now - fb->fOffAt >= slowAbs) {
				/* 0382: dark for a while: the longer tick; RequestPowerChange(1) kicks the timer (wakeKick) */
				ticks = (uint64_t)negroni_fb_offtick_ms * 1000ull / NEGRONI_FB_VSYNC_US;
				if (ticks < NEGRONI_FB_OFF_TICKS) {
					ticks = NEGRONI_FB_OFF_TICKS;
				}
			}
			fb->fDeadline += (ticks - 1) * fb->fTickAbs;
		}
		fb->rearm(sender);
		return;
	}
	uint32_t zPrevShown = fb->fPresentedID;      /* 0390q: FrameInfo only after a real display */
	bool flush = fb->fDirty && (fb->fPendZC || (count % (fb->fPendGPU ? fb->fGpuFlushTicks : fb->fFlushTicks)) == 0);
	bool zc = flush && fb->fPendZC && fb->fZCReady;
	bool gaveUp = false, older = false;
	uint32_t completed = NegroniGPUFenceCompleted();
	if (completed != fb->fSeenCompleted) {
		fb->fSeenCompleted = completed;
		fb->fMovedT0 = now;     /* 0254: the GPU went on */
	}
	if (zc && fb->fZCNextValid) {
		flush = false;          /* the last flip is not taken yet: next tick */
	} else if (flush && !fb->fencePassed(fb->fPendFence, fb->fPendFenceSurface, &gaveUp)) {
		flush = false;          /* 0254: the GPU is not done with it: it stays pending, next tick */
		zc = false;
		older = fb->fOldValid && fb->fencePassed(fb->fOldFence, fb->fOldFenceSurface, &gaveUp);
		if (!older) {
			fb->fStatSkips++;
			__atomic_fetch_add(&negroni_gpu_late_frames, 1, __ATOMIC_RELAXED);    /* 0384 */
		}
	}
	if ((flush || older) && fb->fDbuf && !fb->dbufTarget(older ? fb->fOld : fb->fPending)) {
		flush = older = false;          /* 0269: no panel buffer to write yet: the frame stays pending */
	}
	uint8_t *rec = NULL;
	NegroniSurface *held[NEGRONI_FB_LAYERS] = {}, *gone[NEGRONI_FB_LAYERS] = {};
	uint32_t fences[NEGRONI_FB_LAYERS] = {};
	if (flush || older) {
		rec = (uint8_t *)IOMallocData(NEGRONI_FB_SWAP_REC_SIZE);
		if (rec != NULL && older) {
			/* 0254: the older frame's fence passed first: shown now, the newer one stays pending */
			memcpy(rec, fb->fOld, NEGRONI_FB_SWAP_REC_SIZE);
			memcpy(held, fb->fOldHold, sizeof(held));
			memcpy(fences, fb->fOldFences, sizeof(fences));
			bzero(fb->fOldHold, sizeof(fb->fOldHold));
			fb->fOldValid = false;
			fb->fStatGaveUp += gaveUp;
		} else if (rec != NULL) {
			memcpy(rec, fb->fPending, NEGRONI_FB_SWAP_REC_SIZE);
			memcpy(held, fb->fPendHold, sizeof(held));
			memcpy(fences, fb->fPendFences, sizeof(fences));
			bzero(fb->fPendHold, sizeof(fb->fPendHold));
			fb->fDirty = false;
			fb->fPendZC = false;
			fb->fStatGaveUp += gaveUp;
			if (fb->fOldValid) {
				/* the older waiting frame is older than this one: never shown */
				memcpy(gone, fb->fOldHold, sizeof(gone));
				bzero(fb->fOldHold, sizeof(fb->fOldHold));
				fb->fOldValid = false;
			}
		}
	}
	IOLockUnlock(fb->fLock);
	for (uint32_t layer = 0; layer < NEGRONI_FB_LAYERS; layer++) {
		if (gone[layer] != NULL) {
			negroni_surface_hold(gone[layer], false);
			gone[layer]->release();
		}
	}
	fb->releaseBusy(false);
	if (rec != NULL && zc) {
		fb->flip(held[0], get32(rec, 0x50));    /* takes held[0]'s retain and hold */
		IOFreeData(rec, NEGRONI_FB_SWAP_REC_SIZE);
		fb->fStatZC++;
	} else if (rec != NULL) {
		uint64_t t0 = mach_absolute_time();
		uint32_t fence = fb->present(rec, held, fences);
		fb->dbufQueued(fence);          /* 0269: that buffer flips when the copy is done */
		uint64_t dt = mach_absolute_time() - t0;
		fb->fStatCopyAbs += dt;
		if (dt > fb->fStatCopyMaxAbs) {
			fb->fStatCopyMaxAbs = dt;
		}
		if (fence != 0) {
			fb->fStatGPU++;
		} else {
			fb->fStatCPU++;
		}
		if (fb->fZCActive) {
			/* the panel memory has this frame (the GPU's copy done) before the pipes go back to it */
			NegroniGPUFenceWait(fence, NEGRONI_FB_GPU_COPY_WAIT_MS);
			fb->zeroCopyStop(false);
		}
		fb->keepBusy(held, fence);      /* until the GPU has read them (fence 0: now) */
		IOLockLock(fb->fLock);
		if (fb->fZCNextValid && get32(rec, 0x50) > fb->fZCNextID) {
			fb->fZCNextID = get32(rec, 0x50);       /* 0254: on screen when the engine takes the panel memory back */
		} else if (get32(rec, 0x50) > fb->fPresentedID && !fb->fZCNextValid) {
			fb->fPresentedID = get32(rec, 0x50);
			IOLockWakeup(fb->fLock, &fb->fPresentedID, true);     /* oc: swapWait sleepers */
		}
		IOLockUnlock(fb->fLock);
		IOFreeData(rec, NEGRONI_FB_SWAP_REC_SIZE);
	}
	if (notifyLate && fb->fPresentedID != zPrevShown) {
		/* 0390q: a frame was displayed this tick: this is the FrameInfo moment. */
		IOLockLock(fb->fLock);
		fb->notifyVsync(values);
		IOLockUnlock(fb->fLock);
	}
	if (fb->fFinishPending) {
		/* 0267: the CPU's drawing over a GPU copy (0256 shift, badges), after CoreAnimation has its tick */
		uint64_t t0 = mach_absolute_time();
		fb->presentFinish();
		uint64_t dt = mach_absolute_time() - t0;
		fb->fStatCopyAbs += dt;
		if (dt > fb->fStatCopyMaxAbs) {
			fb->fStatCopyMaxAbs = dt;
		}
	}
	fb->dbufTick(false);            /* 0269: a CPU copy (and its drawing) is done now: flip at once */
	fb->rearm(sender);
}

/* 0382: RequestPowerChange(1) while the off tick is long: tick now (rearm() restarts the deadlines). */
void
AppleCLCD::wakeKick(void)
{
	__atomic_store_n(&fWakeKick, true, __ATOMIC_RELEASE);
	if (fVsync != NULL) {
		fVsync->wakeAtTime(mach_absolute_time());
	}
}

/* The vsync notification to every client (fLock held). */
void
AppleCLCD::notifyVsync(const uint64_t *values)
{
	{ /* 0399 */
		char zpv[96];
		int zpl = snprintf(zpv, sizeof(zpv), "zeus nvs clients=%u late=%u pow=%u pres=%u\n",
			fClients->getCount(), fNotifyLate, fPowerOff, fPresentedID);
		if (zpl > 0) {
			negroni_log_append(zpv, zpl);
		}
	}

	for (unsigned int i = 0; i < fClients->getCount(); i++) {
		IOMobileFramebufferUserClient *client =
		    (IOMobileFramebufferUserClient *)fClients->getObject(i);
		client->notify(NEGRONI_FB_NOTIFY_VSYNC, values, 6);
		/* 0401: the legacy FrameInfo channel (sel 72 / rnp type 3): the global
			* registration (0400) makes this survive the client churn. */
		/*
		 * 0390u: enqueue the FrameInfo entry into the shared data queue.  The
		 * queue's own notification (the bare header) wakes the reader; the
		 * entry itself carries the shown frame's id and the display time.
		 */
		{
			/* 0390z: prefer the ES (accelerator event-stream) queue: that is the
			 * one backboardd maps via IOConnectMapMemory(type 0x38). */
			IOSharedDataQueue *zesq = (gNegESQueue != NULL) ? gNegESQueue
			    : client->fFrameInfoQueue;
			if (zesq != NULL) {
				/* 0407: the FrameInfo payload is what IOMobileFramebuffer's
				 * _PackAndDispatchFrameInfoNotifictionData reads at fb+0xe38:
				 *   +0x00 u64 mask   (bit i = names[i] is present)
				 *   +0x08 u32 id     (passed to CA's frame_info_callback)
				 *   +0x0c u32 pad
				 *   +0x10 u64 value  (one per set bit, ascending; bit31: 32-bit halves)
				 * SupportedFrameInfo gives us ONE name (names[0] is a valid ""),
				 * so the mask must stay 1.  The old 24-byte {count, host_ts,
				 * interval} made the second entry mask=2 -> names[1]=NULL ->
				 * CFStringCreateWithCString(NULL) -> strlen(NULL), boot 433.
				 * id must be non-zero: id 0 takes collect_frame_info's special
				 * clear path; 0x5a...... never matches a CA swap id. */
				struct {
					uint64_t mask;
					uint32_t id;
					uint32_t pad;
					uint64_t value[3];
				} entry;
				uint64_t znow = mach_absolute_time();

				/* 0409: mask 0x7 = the three names sel 74 reports.  id must be the
				 * shown frame's swap id: collect_frame_info(id) looks the FrameInfo
				 * up; the old 0x5a0000xx never matched and CA stalled after 24. */
				entry.mask = 0x7;
				entry.id = fPresentedID;
				entry.pad = 0;
				entry.value[0] = znow;      /* Presentation_time */
				entry.value[1] = znow;      /* Requested_presentation */
				entry.value[2] = 0;         /* Last_Fence_or_Event_Time: none */
				zesq->enqueue(&entry, sizeof(entry));
			}
		}
	}
}

/*
 * 0254: the next tick at the next deadline, not one period after the end of this handler. A
 * deadline already gone is skipped to the next one ahead, and each skipped one is a late tick.
 */
void
AppleCLCD::rearm(IOTimerEventSource *sender)
{
	uint64_t now = mach_absolute_time();

	if (__atomic_exchange_n(&fWakeKick, false, __ATOMIC_ACQ_REL)) {
		fDeadline = now;        /* 0382: the display came on during a long off tick: full rate from now */
		fTeAdjAbs = 0;
	}

	/* 0259: the TE lock moves the next deadline by at most a quarter period; the step after is a full one */
	int64_t step = (int64_t)fTickAbs + fTeAdjAbs;
	fTeAdjAbs = 0;
	fDeadline += (uint64_t)step;
	if (fDeadline <= now) {
		uint64_t missed = (now - fDeadline) / fTickAbs + 1;
		fDeadline += missed * fTickAbs;
		fStatLate += (uint32_t)missed;
	}
	sender->wakeAtTime(fDeadline);
}

/*
 * 0254: the fence is done, or the tick need not wait for it: the GPU has written no fence for
 * NEGRONI_FB_GPU_STUCK_MS while the tick waited, or the fence is at or before a given-up one
 * (one ring, fences done in order). Work loop only.
 */
bool
AppleCLCD::fenceGone(uint32_t fence)
{
	if (NegroniGPUFenceDone(fence)) {
		return true;
	}
	if (fGaveUpFence != 0 && NegroniGPUFenceDone(fGaveUpFence)) {
		fGaveUpFence = 0;       /* the GPU went past it */
	}
	if (fWaitFence != 0 && !NegroniGPUFenceDone(fWaitFence) && mach_absolute_time() - fMovedT0 > fStuckAbs) {
		return true;            /* hung (RedwoodGPU stops it only when someone waits 2 s) */
	}
	return fGaveUpFence != 0 && (int32_t)(fence - fGaveUpFence) <= 0;
}

/*
 * 0254: the tick may go past this fence (of surface id surface): done, or given up. Never waits.
 * A slow GPU is waited for: the oldest fence the tick waits for is given up only after
 * NEGRONI_FB_GPU_GIVEUP_MS since the tick first saw it and a GPU client closed meanwhile, or
 * when the GPU hangs (fenceGone). Logged once per surface id.
 */
bool
AppleCLCD::fencePassed(uint32_t fence, uint32_t surface, bool *gaveUp)
{
	if (NegroniGPUFenceDone(fence)) {
		return true;
	}
	if (!fenceGone(fence)) {
		uint64_t now = mach_absolute_time();
		if (fWaitFence == 0 || NegroniGPUFenceDone(fWaitFence)) {
			fWaitFence = fence;
			fWaitT0 = now;
			fWaitCloses = NegroniGPUClientCloses();
			fMovedT0 = now;         /* the hang clock starts with the wait */
		} else if ((int32_t)(fence - fWaitFence) < 0) {
			fWaitFence = fence;     /* older than it: pending since fWaitT0 at least */
		}
		if (now - fWaitT0 <= fGiveUpAbs || NegroniGPUClientCloses() == fWaitCloses) {
			return false;
		}
		fGaveUpFence = fWaitFence;
		fWaitFence = 0;
		if (!fenceGone(fence)) {
			return false;   /* a newer fence than the given-up one: the GPU still works on it */
		}
	}
	if (gaveUp != NULL) {
		*gaveUp = true;
	}
	for (uint32_t i = 0; i < NEGRONI_FB_GIVEUP_LOGGED; i++) {
		if (fGaveUpLogged[i] == surface) {
			return true;
		}
	}
	fGaveUpLogged[fGaveUpLogN++ % NEGRONI_FB_GIVEUP_LOGGED] = surface;
	IOLog("NEGRONI FB: gave up on fence %u of surface %u\n", fence, surface);
	return true;
}

/*
 * Per-second statistics (0252): from vsyncFired, work loop only. A late tick came more than
 * 1.5 vsync periods after the one before. One line per second; all counters start again.
 */
static uint64_t
negroni_fb_abs_us(uint64_t abs)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(abs, &ns);
	return ns / 1000;
}

static uint64_t negroni_fb_clients_total;
static uint32_t negroni_open_try, negroni_open_init_fail, negroni_open_start_fail, negroni_open_ok;
static uint32_t negroni_open_nuc, negroni_open_newfail;
static uint64_t negroni_fb_sel_total;
static uint64_t negroni_fb_sel_calls[64];

static int
negroni_fb_count_iomfb(void)
{
	int n = 0;
	OSPtr<OSDictionary> m = IOService::serviceMatching("IOMobileFramebuffer");
	OSPtr<OSIterator> it = IOService::getMatchingServices(m);
	if (it) {
		while (it->getNextObject() != NULL && n < 32) {
			n++;
		}
	}
	return n;
}

static void
negroni_fb_dt_dump(void)
{
	OSPtr<IORegistryEntry> armio = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
	int n = 0, ds = 0;

	if (!armio) {
		IOLog("NEGRONI FB DIAG: no /arm-io DT node; IOMFB matches %d\n",
		    negroni_fb_count_iomfb());
		return;
	}
	OSPtr<OSIterator> it = armio->getChildIterator(gIODTPlane);
	if (it) {
		OSObject *o;
		while ((o = it->getNextObject()) != NULL && n < 24) {
			IORegistryEntry *c = OSDynamicCast(IORegistryEntry, o);
			char tbuf[32];
			const char *type = "?";
			OSObject *p;
			if (c == NULL) {
				continue;
			}
			p = c->getProperty("device_type");
			if (p != NULL) {
				OSString *s = OSDynamicCast(OSString, p);
				if (s != NULL) {
					strlcpy(tbuf, s->getCStringNoCopy(), sizeof(tbuf));
					type = tbuf;
				} else {
					OSData *d = OSDynamicCast(OSData, p);
					if (d != NULL && d->getLength() > 0) {
						size_t tl = d->getLength();
						if (tl > sizeof(tbuf) - 1) {
							tl = sizeof(tbuf) - 1;
						}
						memcpy(tbuf, d->getBytesNoCopy(), tl);
						tbuf[tl] = 0;
						type = tbuf;
					}
				}
			}
			if (strncmp(type, "display-subsystem", 17) == 0) {
				ds++;
			}
			IOLog("NEGRONI FB DIAG: arm-io %s type %s\n", c->getName(), type);
			n++;
		}
	}
	IOLog("NEGRONI FB DIAG: arm-io children %d display-subsystem %d IOMFB matches %d\n",
	    n, ds, negroni_fb_count_iomfb());
}

void
AppleCLCD::statTick(uint64_t now)
{
	if (now > fDeadline && now - fDeadline > fStatLateAbs) {
		fStatLate++;            /* 0254: more than half a period after its deadline */
	}
	fStatLastTick = now;
	if (fStatT0 == 0) {
		fStatT0 = now;
		return;
	}
	if (now - fStatT0 < fStatSecAbs) {
		return;
	}
	uint32_t swaps = __atomic_exchange_n(&fStatSwaps, 0, __ATOMIC_RELAXED);
	uint32_t waits = __atomic_exchange_n(&fStatWaits, 0, __ATOMIC_RELAXED);
	uint32_t timeouts = __atomic_exchange_n(&fStatWaitTimeouts, 0, __ATOMIC_RELAXED);
	uint64_t waitAbs = __atomic_exchange_n(&fStatWaitAbs, 0, __ATOMIC_RELAXED);
	uint64_t waitMax = __atomic_exchange_n(&fStatWaitMaxAbs, 0, __ATOMIC_RELAXED);
	uint32_t copies = fStatCPU + fStatGPU;
	{
		/* 0410: pixel probes on an absolute clock.  Before, fStatT0 was reset every
		 * second so the 8 s / 20 s marks were never reached and nothing was ever
		 * dumped.  The screen-content dump is the only direct evidence of what the
		 * compositor put on the panel. */
		static uint64_t zabs0;
		if (zabs0 == 0) {
			zabs0 = now;
		}
		/* 0410: once a second: how much of the panel is non-black and how many
		 * distinct colours among 960 samples. */
		{
			static uint64_t znext;
			if (now >= znext && fPixels != 0 && fWidth > 0 && fHeight > 0) {
				uint32_t znz = 0, zn = 0, zmax = 0, zcolors = 0, zc[16];
				znext = now + fStatSecAbs;
				for (uint32_t gy = 0; gy < 24; gy++) {
					for (uint32_t gx = 0; gx < 40; gx++) {
						uint32_t x = gx * fWidth / 40, y = gy * fHeight / 24;
						uint32_t p = *(volatile uint32_t *)(fPixels + (uint64_t)y * fRowBytes + (uint64_t)x * 4) & 0xffffff;
						uint32_t k;
						zn++;
						if (p != 0) znz++;
						if (p > zmax) zmax = p;
						for (k = 0; k < zcolors; k++) {
							if (zc[k] == p) break;
						}
						if (k == zcolors && zcolors < 16) zc[zcolors++] = p;
					}
				}
				char zg[160];
				int zgl = snprintf(zg, sizeof(zg), "zeus fbpx t=%llu %u/%u max %06x colors %u\n",
				    (unsigned long long)((now - zabs0) / (fStatSecAbs ? fStatSecAbs : 1)), znz, zn, zmax, zcolors);
				if (zgl > 0) negroni_log_append(zg, zgl);
			}
		}
		/* 0410: ASCII 60x80 of the panel at 15 s and then every 15 s up to 285 s. */
		{
			static uint64_t zshotAt;
			if (zshotAt == 0) zshotAt = zabs0 + fStatSecAbs * 15;
			if (now >= zshotAt && zshotAt != (uint64_t)-1 && fPixels != 0 && fWidth > 0 && fHeight > 0) {
				static const char zpal[] = " .:-=+*#%@";
				char zh[96];
				int zhl = snprintf(zh, sizeof(zh), "NEGRONI FB SHOT t=%llu w %u h %u rb %u pres %u\n",
				    (unsigned long long)((now - zabs0) / (fStatSecAbs ? fStatSecAbs : 1)), fWidth, fHeight, fRowBytes, fPresentedID);
				if (zhl > 0) negroni_log_append(zh, zhl);
				for (int gy = 0; gy < 60; gy++) {
					char zl[96]; int zn = 0;
					for (int gx = 0; gx < 80; gx++) {
						uint32_t x = (uint32_t)((uint64_t)gx * fWidth / 80);
						uint32_t y = (uint32_t)((uint64_t)gy * fHeight / 60);
						uint32_t p = *(volatile uint32_t *)(fPixels + (uint64_t)y * fRowBytes + (uint64_t)x * 4);
						uint32_t lum = ((p >> 16) & 0xff) + ((p >> 8) & 0xff) * 2 + (p & 0xff);
						zl[zn++] = zpal[lum * 9 / (255 * 4)];
					}
					zl[zn++] = 10;
					negroni_log_append(zl, zn);
				}
				if (now - zabs0 > fStatSecAbs * 285) {
					zshotAt = (uint64_t)-1;
				} else {
					zshotAt = now + fStatSecAbs * 15;
				}
			}
		}
	}
	/* 0382: dark and nothing happened: no lines (the counters still restart), at most every negronifb_offstat_s */
	fStatQuiet = __atomic_load_n(&negroni_display_asleep, __ATOMIC_ACQUIRE) && swaps == 0 && copies == 0 &&
	    fStatZC == 0 && waits == 0 && timeouts == 0 && fStatGaveUp == 0 &&
	    (negroni_fb_offstat_s == 0 || now - fStatPrintAt < (uint64_t)negroni_fb_offstat_s * fStatSecAbs);
	if (!fStatQuiet) {
		fStatPrintAt = now;
		IOLog("NEGRONI FB STAT: swaps/s %u presents/s %u (cpu %u gpu %u zc %u) copy avg/max us %llu/%llu "
	    "late ticks %u swapwait calls %u waited us avg/max %llu/%llu timeouts %u gpu-wait skips %u gave-up %u gpu-behind %u\n",
	    swaps, copies + fStatZC, fStatCPU, fStatGPU, fStatZC,
	    copies ? negroni_fb_abs_us(fStatCopyAbs) / copies : 0, negroni_fb_abs_us(fStatCopyMaxAbs),
	    fStatLate, waits, waits ? negroni_fb_abs_us(waitAbs) / waits : 0, negroni_fb_abs_us(waitMax), timeouts,
	    fStatSkips, fStatGaveUp, fStatBehind);
	}
	if (!fStatQuiet) {
		/* 0441: FB PX read 4500 samples of the write-combined panel every second and FB CLI was
		 * bring-up diagnostics; both are opt-in now (negronifb_pxlog=1). */
		static int zpxlog = -1;
		if (zpxlog < 0) {
			zpxlog = 0;
			PE_parse_boot_argn("negronifb_pxlog", &zpxlog, sizeof(zpxlog));
		}
		if (zpxlog) {
		uint64_t gopens = __atomic_load_n(&negroni_fb_clients_total, __ATOMIC_RELAXED);
		uint64_t gcalls = __atomic_load_n(&negroni_fb_sel_total, __ATOMIC_RELAXED);
		{
			uint32_t znz = 0, zn = 0;
			if (fPixels != 0) {
				uint64_t ztotal = (uint64_t)fRowBytes * fHeight;
				for (uint64_t zo = 0; zo + 4 <= ztotal; zo += 4096) {
					zn++;
					if (*(volatile uint32_t *)(fPixels + zo) != 0) {
						znz++;
					}
				}
			}
			IOLog("NEGRONI FB PX: %u/%u nonzero samples\n", znz, zn);
		}
		IOLog("NEGRONI FB CLI: opens %llu calls %llu (s3 %llu s4 %llu s5 %llu s6 %llu s12 %llu s18 %llu) opn try %u initfail %u startfail %u ok %u nuc %u newfail %u\n",
		    gopens, gcalls,
		    __atomic_load_n(&negroni_fb_sel_calls[3], __ATOMIC_RELAXED),
		    __atomic_load_n(&negroni_fb_sel_calls[4], __ATOMIC_RELAXED),
		    __atomic_load_n(&negroni_fb_sel_calls[5], __ATOMIC_RELAXED),
		    __atomic_load_n(&negroni_fb_sel_calls[6], __ATOMIC_RELAXED),
		    __atomic_load_n(&negroni_fb_sel_calls[12], __ATOMIC_RELAXED),
		    __atomic_load_n(&negroni_fb_sel_calls[18], __ATOMIC_RELAXED),
		    __atomic_load_n(&negroni_open_try, __ATOMIC_RELAXED),
		    __atomic_load_n(&negroni_open_init_fail, __ATOMIC_RELAXED),
		    __atomic_load_n(&negroni_open_start_fail, __ATOMIC_RELAXED),
		    __atomic_load_n(&negroni_open_ok, __ATOMIC_RELAXED),
		    __atomic_load_n(&negroni_open_nuc, __ATOMIC_RELAXED),
		    __atomic_load_n(&negroni_open_newfail, __ATOMIC_RELAXED));
		}
	}
	{
		char zs[128];
		int zl = snprintf(zs, sizeof(zs), "zeus fb st sw %u pr %u cl %llu\n",
		    swaps, copies + fStatZC,
		    (unsigned long long)__atomic_load_n(&negroni_fb_clients_total, __ATOMIC_RELAXED));
		if (zl > 0) {
			negroni_log_append(zs, zl);
		}
	}
	{
		static uint64_t zdiag_next;
		if (zdiag_next == 0) {
			zdiag_next = now + fStatSecAbs * 30;
		} else if (now >= zdiag_next) {
			zdiag_next = now + fStatSecAbs * 60;
			negroni_fb_dt_dump();
		}
	}
	fStatT0 = now;
	fStatCPU = fStatGPU = fStatZC = fStatLate = fStatSkips = fStatGaveUp = fStatBehind = 0;
	fStatCopyAbs = fStatCopyMaxAbs = 0;
	if (fDbuf && !fStatQuiet) {
		IOLog("NEGRONI FB DBUF: flips/s %u waits %u in-place %u latch max us %llu (buffer %d shown, %d flipped, %llu flips)\n",
		    fStatDbFlips, fStatDbWaits, fStatDbInPlace, negroni_fb_abs_us(fStatDbLatchMaxAbs), fDbShown, fDbFlipped,
		    fDbFlipsTotal);
		fStatDbFlips = fStatDbWaits = fStatDbInPlace = 0;
		fStatDbLatchMaxAbs = 0;
	}
	if (fTeMode != 0 || fVrrMode != 0) {
		teLog();
	}
}

/* ---------------------------------------------------------------------- */
/* 0259: TE-locked vsync and idle refresh switching                        */
/* ---------------------------------------------------------------------- */

static uint64_t
negroni_fb_us_abs(uint64_t us)
{
	uint64_t abs;

	nanoseconds_to_absolutetime(us * 1000ull, &abs);
	return abs;
}

/*
 * Boot-args: negronifb_te=1 phase-locks the vsync tick to the panel's TE as the display
 * engine's tearcheck counter reports it (=2 also enables and logs INTF_VSYNC_TIMESTAMP);
 * negronifb_te_off=N: the tick N us after the TE (negative: before the next TE; default
 * NEGRONI_TE_TARGET_DEFAULT). negronifb_vrr=1: after negronifb_vrr_ms without a swap the panel
 * holds each picture for 120/negronifb_vrr_fps TEs (DCS BD[0x14]) and the auto-refresh sends one
 * frame per that many TEs; =2: the panel's 60 Hz (or 90 Hz, negronifb_vrr_fps=90) timing-switch
 * command set, back to the 120 Hz set on the next swap; =3: the auto-refresh divider only (no
 * DCS). negronifb_vrr_hs=1|0 forces the DCS transmission mode (default: high-speed for mode 2 as
 * Android's dsi_hs_mode, low-power for mode 1 like the brightness). All default off.
 */
/*
 * 0353: wait until the tearcheck frame counter (INTF_TEAR_INT_COUNT_VAL bits 31:16, one count per
 * TE) advanced by frames. Returns the frames seen, -1 when the counter is not mapped (negronifb_te
 * and negronifb_vrr both 0), -2 on timeout. Sleeps 1 ms per poll; any thread.
 */
extern "C" int
negroni_fb_te_wait(uint32_t frames, uint32_t timeout_ms)
{
	vm_offset_t intf = negroni_fb_te_intf;
	if (intf == 0) {
		return -1;
	}
	uint32_t f0 = negroni_dpu_rd(intf + INTF_TEAR_INT_COUNT_VAL) >> 16;
	for (uint32_t ms = 0; ms < timeout_ms; ms++) {
		IOSleep(1);
		uint32_t d = ((negroni_dpu_rd(intf + INTF_TEAR_INT_COUNT_VAL) >> 16) - f0) & 0xffffu;
		if (d >= frames) {
			return (int)d;
		}
	}
	return -2;
}

void
AppleCLCD::teInit(void)
{
	uint32_t te = 0, vrr = 0, fps = NEGRONI_VRR_FPS_DEFAULT, ms = NEGRONI_VRR_IDLE_MS_DEFAULT;
	int32_t off = NEGRONI_TE_TARGET_DEFAULT, hs = -1;

	PE_parse_boot_argn("negronifb_te", &te, sizeof(te));
	PE_parse_boot_argn("negronifb_te_off", &off, sizeof(off));
	PE_parse_boot_argn("negronifb_vrr", &vrr, sizeof(vrr));
	PE_parse_boot_argn("negronifb_vrr_fps", &fps, sizeof(fps));
	PE_parse_boot_argn("negronifb_vrr_ms", &ms, sizeof(ms));
	PE_parse_boot_argn("negronifb_vrr_hs", &hs, sizeof(hs));
	if (te == 0 && vrr == 0) {
		return;
	}
	fIntf = fMdss != 0 ? fMdss + NEGRONI_INTF1_OFF :
	    ml_io_map_unmappable(NEGRONI_INTF1_PA, NEGRONI_INTF1_LEN, NEGRONI_WIMG_IO);
	if (fIntf == 0) {
		IOLog("NEGRONI FB TE: no mapping of INTF_1 (0x%lx): negronifb_te/vrr off\n", NEGRONI_INTF1_PA);
		return;
	}
	negroni_fb_te_intf = fIntf;     /* 0353 */
	uint32_t cfg = negroni_dpu_rd(fIntf + INTF_TEAR_SYNC_CONFIG_VSYNC);
	uint32_t count = negroni_dpu_rd(fIntf + INTF_TEAR_INT_COUNT_VAL);
	uint32_t ar = negroni_dpu_rd(fIntf + INTF_TEAR_AUTOREFRESH_CONFIG);
	uint32_t vsyncCount = cfg & 0x7ffffu;
	fTeInit = negroni_dpu_rd(fIntf + INTF_TEAR_VSYNC_INIT_VAL) & 0xffffu;
	fTeLineNs = vsyncCount != 0 ? (uint32_t)((uint64_t)vsyncCount * 1000000000ull / NEGRONI_TE_VSYNC_CLK_HZ) : 0;
	IOLog("NEGRONI FB TE: INTF_1 tear_en %u sync_cfg 0x%08x (te pin %u, counter %u, vsync_count %u = %u ns/line) "
	    "height %u init %u start %u thresh 0x%08x rd_ptr_irq %u wr_ptr_irq %u wrcount 0x%08x autorefresh 0x%08x "
	    "count 0x%08x (frame %u line %u) tear_line %u vsync_sel %u intf_status 0x%x frame_count %u tear_irq 0x%08x\n",
	    negroni_dpu_rd(fIntf + INTF_TEAR_TEAR_CHECK_EN), cfg, (cfg >> 20) & 1u, (cfg >> 19) & 1u, vsyncCount, fTeLineNs,
	    negroni_dpu_rd(fIntf + INTF_TEAR_SYNC_CONFIG_HEIGHT) & 0xffffu, fTeInit,
	    negroni_dpu_rd(fIntf + INTF_TEAR_START_POS) & 0xffffu, negroni_dpu_rd(fIntf + INTF_TEAR_SYNC_THRESH),
	    negroni_dpu_rd(fIntf + INTF_TEAR_RD_PTR_IRQ) & 0xffffu, negroni_dpu_rd(fIntf + INTF_TEAR_WR_PTR_IRQ) & 0xffffu,
	    negroni_dpu_rd(fIntf + INTF_TEAR_SYNC_WRCOUNT), ar, count, count >> 16, count & 0xffffu,
	    negroni_dpu_rd(fIntf + INTF_TEAR_LINE_COUNT) & 0xffffu, negroni_dpu_rd(fIntf + INTF_TEAR_MDP_VSYNC_SEL),
	    negroni_dpu_rd(fIntf + INTF_STATUS), negroni_dpu_rd(fIntf + INTF_FRAME_COUNT),
	    negroni_dpu_rd(fIntf + INTF_TEAR_INTR_STATUS));
	if (te != 0) {
		if (fTeLineNs == 0) {
			IOLog("NEGRONI FB TE: vsync_count 0: no line clock, negronifb_te off\n");
		} else {
			fTeMode = te;
			fTeTarget = off;
			if (te >= 2) {
				negroni_dpu_wr(fIntf + INTF_VSYNC_TIMESTAMP_CTRL, 1);
			}
			IOLog("NEGRONI FB TE: lock on, target %d us %s the TE\n", off < 0 ? -off : off, off < 0 ? "before" : "after");
		}
	}
	if (vrr != 0) {
		if (vrr != 1 && vrr != 2 && vrr != 3) {
			IOLog("NEGRONI FB VRR: negronifb_vrr=%u unknown: off\n", vrr);
		} else if (vrr != 2 && ar != NEGRONI_VRR_AR_ON_1) {
			IOLog("NEGRONI FB VRR: autorefresh 0x%08x is not on/1 as the UEFI leaves it: mode %u off\n", ar, vrr);
		} else {
			fVrrCall = thread_call_allocate(&AppleCLCD::vrrCall, this);
			if (fVrrCall == NULL) {
				IOLog("NEGRONI FB VRR: no thread call: off\n");
				return;
			}
			fVrrMode = vrr;
			/*
			 * Android sends the timing-switch sets and the min-fps set in dsi_hs_mode (live.dts
			 * 35650-35651, 35693-35699), the brightness in LP (0250 default). 0292: HS for mode 1 too.
			 */
			fVrrHS = hs < 0 ? true : hs != 0;
			fVrrIdleAbs = negroni_fb_us_abs((uint64_t)(ms < 200 ? 200 : ms) * 1000ull);
			if (vrr == 2) {
				fVrrFps = fps == 90 ? 90 : 60;
				fVrrExt = 0;
				fVrrDiv = 1;
			} else {
				fps = fps == 0 ? 1 : (fps > 120 ? 120 : fps);
				fVrrExt = 120 / fps - 1;        /* 10 Hz -> 0x0b, 1 Hz -> 0x77 */
				fVrrExt = fVrrExt > 0x77 ? 0x77 : fVrrExt;
				fVrrDiv = fVrrExt + 1;
				fVrrFps = 120 / fVrrDiv;
			}
			fLastSwapAbs = mach_absolute_time();
			IOLog("NEGRONI FB VRR: mode %u, idle %u Hz (hold 0x%02x, autorefresh 1/%u) after %u ms without a swap, DCS %s\n",
			    vrr, fVrrFps, fVrrExt, fVrrDiv, ms, fVrrHS ? "HS" : "LP");
		}
	}
}

/*
 * One tick: the tearcheck counter restarts at fTeInit on each TE and counts lines, so
 * (line - init) * line time = the time since the TE. The phase is taken at this tick's
 * deadline (a late handler start is not a phase error), compared with the target, and half
 * the error moves the next deadline (bounded to a quarter period). The TE period itself is
 * frames per second from the counter's frame field, and the tick period follows it when it
 * is within 15 % of the nominal one.
 */
void
AppleCLCD::teTick(uint64_t now)
{
	uint32_t v = negroni_dpu_rd(fIntf + INTF_TEAR_INT_COUNT_VAL);
	uint32_t frame = v >> 16, line = v & 0xffffu;
	uint64_t nominalNs;

	absolutetime_to_nanoseconds(fTickNominalAbs, &nominalNs);
	uint32_t nominalUs = (uint32_t)(nominalNs / 1000);
	uint64_t sinceTeNs = 0;
	uint32_t periodUs;
	uint32_t teCount = 0;
	uint64_t teLast = 0;
	/*
	 * 0389: with the 0295 rd_ptr interrupt live, the TE count and the last TE's stamp come from it. The frame field of
	 * INT_COUNT_VAL does not count while the auto-refresh sends every frame [V usblog-20261027-171256.txt: in the 3330
	 * seconds with autorefresh 0x80000001 the lock had 8193 samples and 388761 "no sample" ticks, te/s 0, while "DPU TE
	 * IRQ: irqs/s 120 rd_ptr 120"], so the lock never ran at 120 Hz and the tick drifted against the panel's TE. The
	 * period is measured between TE stamps (not tick times) over >= 1 s; the phase is the stamp's age at the deadline.
	 */
	if (negroni_dpu_te_count(&teCount, &teLast) && negroni_dpu_te_since(now, &sinceTeNs)) {
		if (!fTeIrqSeen) {
			fTeIrqSeen = true;
			fTeIrqC0 = fTeIrqLast = teCount;
			fTeIrqT0 = teLast;
			return;
		}
		if (!fTeIrqLogged) {
			fTeIrqLogged = true;
			IOLog("NEGRONI FB TE: 0389 lock on the rd_ptr interrupt's TE count and stamp (the INT_COUNT_VAL frame field "
			    "is used only without it)\n");
		}
		fTeFrames += teCount - fTeIrqLast;
		fTeIrqLast = teCount;
		fTeStopped = 0;
		uint32_t n = teCount - fTeIrqC0;
		if (teLast > fTeIrqT0 && teLast - fTeIrqT0 >= fStatSecAbs && n != 0) {
			uint64_t per = (teLast - fTeIrqT0) / n;
			fTePeriodUs = (uint32_t)negroni_fb_abs_us(per);
			fTeIrqC0 = teCount;
			fTeIrqT0 = teLast;
			uint32_t lo = nominalUs - nominalUs * 15 / 100, hi = nominalUs + nominalUs * 15 / 100;
			fTickAbs = (fTePeriodUs >= lo && fTePeriodUs <= hi) ? per : fTickNominalAbs;
		}
		periodUs = fTePeriodUs != 0 ? fTePeriodUs : nominalUs;
		if (sinceTeNs > 2ull * periodUs * 1000ull) {
			fTeNoSample++;
			return;
		}
	} else {
		/* the INT_COUNT_VAL counter (0259) */
		if (!fTeSeen) {
			fTeSeen = true;
			fTeLastFrame = fTeFirstFrame = frame;
			fTeFirstAbs = now;
			return;
		}
		uint32_t df = (frame - fTeLastFrame) & 0xffffu;
		fTeLastFrame = frame;
		fTeFrames += df;
		if (df == 0) {
			if (++fTeStopped == 120) {
				IOLog("NEGRONI FB TE: no TE for 120 ticks (count 0x%08x)\n", v);
			}
		} else {
			if (fTeStopped >= 120) {
				IOLog("NEGRONI FB TE: TE back after %u ticks\n", fTeStopped);
				fTeFirstFrame = frame;
				fTeFirstAbs = now;
			}
			fTeStopped = 0;
		}
		uint64_t window = now - fTeFirstAbs;
		uint32_t frames = (frame - fTeFirstFrame) & 0xffffu;
		if (window >= fStatSecAbs && frames != 0) {
			fTePeriodUs = (uint32_t)(negroni_fb_abs_us(window) / frames);
			fTeFirstFrame = frame;
			fTeFirstAbs = now;
			/* the tick period follows the measured TE period (bounded; the nominal one when unsure) */
			uint32_t lo = nominalUs - nominalUs * 15 / 100, hi = nominalUs + nominalUs * 15 / 100;
			fTickAbs = (fTePeriodUs >= lo && fTePeriodUs <= hi) ? negroni_fb_us_abs(fTePeriodUs) : fTickNominalAbs;
		}
		periodUs = fTePeriodUs != 0 ? fTePeriodUs : nominalUs;
		if (fTeStopped != 0 && df == 0 && fTeStopped > 2) {
			fTeNoSample++;
			return;                 /* no TE for several ticks: no phase to lock on */
		}
		if (line < fTeInit) {
			fTeNoSample++;
			return;
		}
		sinceTeNs = (uint64_t)(line - fTeInit) * fTeLineNs;
		if (sinceTeNs > 2ull * periodUs * 1000ull) {
			fTeNoSample++;
			return;                 /* the counter ran past a frame: no TE came */
		}
	}
	int64_t lateNs = 0;
	if (now > fDeadline) {
		uint64_t ns;
		absolutetime_to_nanoseconds(now - fDeadline, &ns);
		lateNs = (int64_t)ns;
	}
	int32_t phase = (int32_t)(((int64_t)sinceTeNs - lateNs) / 1000);
	while (phase < 0) {
		phase += (int32_t)periodUs;
	}
	phase %= (int32_t)periodUs;
	int32_t target = fTeTarget < 0 ? (int32_t)periodUs + fTeTarget : fTeTarget;
	target = target < 0 ? 0 : (target >= (int32_t)periodUs ? (int32_t)periodUs - 1 : target);
	int32_t err = phase - target;
	if (err > (int32_t)periodUs / 2) {
		err -= (int32_t)periodUs;
	} else if (err < -(int32_t)periodUs / 2) {
		err += (int32_t)periodUs;
	}
	/* err > 0: this tick came after the target: the next deadline comes sooner */
	int32_t adj = -err / 2;
	int32_t bound = (int32_t)periodUs / 4;
	adj = adj > bound ? bound : (adj < -bound ? -bound : adj);
	fTePhaseUs = phase;
	fTeErrUs = err;
	fTeAdjUs = adj;
	fTeAdjAbs = adj >= 0 ? (int64_t)negroni_fb_us_abs((uint64_t)adj) : -(int64_t)negroni_fb_us_abs((uint64_t)(-adj));
	fTeSamples++;
	fTeErrSum += err < 0 ? -err : err;
	if ((err < 0 ? -err : err) > fTeErrMax) {
		fTeErrMax = err < 0 ? -err : err;
	}
	if ((err < 0 ? -err : err) <= NEGRONI_TE_LOCK_US) {
		fTeLocked++;
	}
}

/* One line per second after the STAT line (statTick). */
void
AppleCLCD::teLog(void)
{
	if (fTeMode != 0 && fIntf != 0) {
		uint32_t frames = fTeFrames;
		fTeFrames = 0;
		char ts[48] = "";
		if (fTeMode >= 2) {
			uint64_t t = (uint64_t)negroni_dpu_rd(fIntf + INTF_VSYNC_TIMESTAMP1) << 32 |
			    negroni_dpu_rd(fIntf + INTF_VSYNC_TIMESTAMP0);
			snprintf(ts, sizeof(ts), " ts 0x%llx (+%llu)", t, t - fTeTs);
			fTeTs = t;
		}
		if (!fStatQuiet) {      /* 0382 */
		IOLog("NEGRONI FB TE: te/s %u period us %u tick us %llu phase us %d target %d err avg/max us %lld/%d "
		    "adj us %d locked %u/%u ticks (no sample %u) count 0x%08x autorefresh 0x%08x%s\n",
		    frames, fTePeriodUs, negroni_fb_abs_us(fTickAbs), fTePhaseUs,
		    fTeTarget < 0 ? (int32_t)(fTePeriodUs != 0 ? fTePeriodUs : 8333) + fTeTarget : fTeTarget,
		    fTeSamples != 0 ? fTeErrSum / fTeSamples : 0, fTeErrMax, fTeAdjUs, fTeLocked, fTeSamples, fTeNoSample,
		    negroni_dpu_rd(fIntf + INTF_TEAR_INT_COUNT_VAL), negroni_dpu_rd(fIntf + INTF_TEAR_AUTOREFRESH_CONFIG), ts);
		}
		fTeLocked = fTeSamples = fTeNoSample = 0;
		fTeErrSum = 0;
		fTeErrMax = 0;
	}
	if (fVrrMode != 0 && !fStatQuiet) {     /* 0382 */
		IOLockLock(fLock);
		uint32_t state = fVrrState;
		uint64_t idleAbs = fVrrIdleTotalAbs + (state == kNegroniVrrIdle ? mach_absolute_time() - fVrrIdleAt : 0);
		IOLockUnlock(fLock);
		static const char *const names[] = { "active", "going idle", "idle", "waking" };
		IOLog("NEGRONI FB VRR: %s (idle %u Hz)%s, %u idle periods, idle %llu ms in all, DCS errors %u\n",
		    names[state & 3], fVrrFps, fVrrDisabled ? " OFF after a failed switch" : "", fVrrIdleCount,
		    negroni_fb_abs_us(idleAbs) / 1000, fVrrDcsErrors);
	}
}

/* Work loop, fLock held: no swap for negronifb_vrr_ms while the display is on: go idle. */
void
AppleCLCD::vrrTick(uint64_t now)
{
	if (fVrrMode == 0 || fVrrDisabled || fPowerOff || fVrrState != kNegroniVrrActive || fLastSwapAbs == 0 ||
	    now - fLastSwapAbs < fVrrIdleAbs) {
		return;
	}
	fVrrState = kNegroniVrrGoingIdle;
	if (!fVrrBusy) {
		fVrrBusy = true;
		thread_call_enter(fVrrCall);
	}
}

/*
 * fLock held, any thread (swap: backboardd; RequestPowerChange; the tick). Back to the full
 * rate: the auto-refresh divider goes back at once (one register write, the engine sends the
 * next frame on the next TE), the DCS follows on the thread call.
 */
void
AppleCLCD::vrrWakeLocked(void)
{
	if (fVrrMode == 0 || fVrrState == kNegroniVrrActive || fVrrState == kNegroniVrrWaking) {
		return;
	}
	if (fVrrMode != 2 && fIntf != 0) {
		negroni_dpu_wr(fIntf + INTF_TEAR_AUTOREFRESH_CONFIG, NEGRONI_VRR_AR_ON_1);
	}
	fVrrState = kNegroniVrrWaking;
	if (!fVrrBusy) {
		fVrrBusy = true;
		thread_call_enter(fVrrCall);
	}
}

void
AppleCLCD::vrrCall(thread_call_param_t p0, __unused thread_call_param_t p1)
{
	((AppleCLCD *)p0)->vrrWork();
}

extern "C" uint32_t negroni_dpu_te_rate(uintptr_t intf, uint32_t fps);    /* bsd/dev/negroni_dpu.c (0294) */

/* Mode 2: the tick, CoreAnimation's interval and the refresh property follow the panel rate. */
/* 0364: one number into a dictionary */
static void
negroni_fb_dict_num(OSDictionary *d, const char *key, uint64_t value)
{
	OSNumber *n = OSNumber::withNumber(value, 32);
	if (n != NULL) {
		d->setObject(key, n);
		n->release();
	}
}

static bool negroni_fb_modes_on;          /* 0364: TimingElements published (GetBlock 0x40 answers) */
#define NEGRONI_FB_TIMING_ID              1
#define NEGRONI_FB_COLOR_ID               1

/*
 * 0364: the display mode the way CoreAnimation reads it (header comment). Keys and layout as HakiOS
 * MiniIOMobileFramebuffer.cpp:329-379 (APSL 2.0); the size is the presented one (GetDisplaySize).
 */
void
AppleCLCD::publishModes(void)
{
	uint32_t on = 1;
	/* MODE-2: publish two timing elements (120 Hz ID 1, 60 Hz ID 2) by default.
	 * QuartzCore 20H392 IOMFBDisplay::update_framebuffer_locked only calls
	 * update_digital_modes() when CFArrayGetCount(ColorElements) > 1 OR
	 * CFArrayGetCount(TimingElements) >= 2 (boots <= 517: one colour and one
	 * timing made it skip the parser and fall back to invalid mode -1, leaving
	 * Display::mode = 0 -> AppleInternalDisplay::heartbeat_rate() 65536/0 = inf
	 * -> CAHostTimeWithTime(inf) = 0 -> CADisplayTimer period 0 -> display
	 * timer fires at 1 kHz).  GetBlock 0x40 keeps returning colour 1, timing 1
	 * (120 Hz) as the current mode; negronifb_modehz still overrides the
	 * primary rate. */
	uint32_t hz = 1000000u / NEGRONI_FB_VSYNC_US;
	PE_parse_boot_argn("negronifb_modes", &on, sizeof(on));
	PE_parse_boot_argn("negronifb_modehz", &hz, sizeof(hz));
	if (on == 0) {
		IOLog("NEGRONI FB: modes: off (negronifb_modes=0): no TimingElements, CoreAnimation uses the refresh interval\n");
		return;
	}
	if (hz < 1 || hz > 1000000u / NEGRONI_FB_VSYNC_US) {
		hz = 1000000u / NEGRONI_FB_VSYNC_US;
	}
	uint32_t hz2 = (hz == 60) ? 120 : 60;
	const uint64_t rate = (uint64_t)hz << 16;       /* 16.16 fixed point */
	const uint64_t rate2 = (uint64_t)hz2 << 16;
	OSDictionary *timing = OSDictionary::withCapacity(8);
	OSDictionary *horizontal = OSDictionary::withCapacity(4);
	OSDictionary *vertical = OSDictionary::withCapacity(4);
	OSDictionary *timing2 = OSDictionary::withCapacity(8);
	OSDictionary *horizontal2 = OSDictionary::withCapacity(4);
	OSDictionary *vertical2 = OSDictionary::withCapacity(4);
	OSDictionary *color = OSDictionary::withCapacity(8);
	OSArray *timings = OSArray::withCapacity(2);
	OSArray *colors = OSArray::withCapacity(1);
	if (timing != NULL && horizontal != NULL && vertical != NULL &&
	    timing2 != NULL && horizontal2 != NULL && vertical2 != NULL &&
	    color != NULL && timings != NULL && colors != NULL) {
		negroni_fb_dict_num(color, "ID", NEGRONI_FB_COLOR_ID);
		negroni_fb_dict_num(color, "PixelEncoding", 0);         /* RGB 4:4:4 */
		negroni_fb_dict_num(color, "Depth", 8);
		negroni_fb_dict_num(color, "Colorimetry", 1);
		negroni_fb_dict_num(color, "EOTF", 1);
		negroni_fb_dict_num(color, "DynamicRange", 0);
		negroni_fb_dict_num(color, "Score", 1);
		color->setObject("IsVirtual", kOSBooleanFalse);
		colors->setObject(color);
		negroni_fb_dict_num(horizontal, "Active", fLogicalW);
		negroni_fb_dict_num(horizontal, "Total", fLogicalW);
		negroni_fb_dict_num(horizontal, "SyncRate", rate);
		negroni_fb_dict_num(horizontal, "PreciseSyncRate", rate);
		negroni_fb_dict_num(vertical, "Active", fLogicalH);
		negroni_fb_dict_num(vertical, "Total", fLogicalH);
		negroni_fb_dict_num(vertical, "SyncRate", rate);
		negroni_fb_dict_num(vertical, "PreciseSyncRate", rate);
		negroni_fb_dict_num(timing, "ID", NEGRONI_FB_TIMING_ID);
		negroni_fb_dict_num(timing, "Score", 2);
		timing->setObject("IsVirtual", kOSBooleanFalse);
		timing->setObject("IsOverscanned", kOSBooleanFalse);
		timing->setObject("HorizontalAttributes", horizontal);
		timing->setObject("VerticalAttributes", vertical);
		timing->setObject("ColorModes", colors);
		timings->setObject(timing);
		negroni_fb_dict_num(horizontal2, "Active", fLogicalW);
		negroni_fb_dict_num(horizontal2, "Total", fLogicalW);
		negroni_fb_dict_num(horizontal2, "SyncRate", rate2);
		negroni_fb_dict_num(horizontal2, "PreciseSyncRate", rate2);
		negroni_fb_dict_num(vertical2, "Active", fLogicalH);
		negroni_fb_dict_num(vertical2, "Total", fLogicalH);
		negroni_fb_dict_num(vertical2, "SyncRate", rate2);
		negroni_fb_dict_num(vertical2, "PreciseSyncRate", rate2);
		negroni_fb_dict_num(timing2, "ID", NEGRONI_FB_TIMING_ID + 1);
		negroni_fb_dict_num(timing2, "Score", 1);
		timing2->setObject("IsVirtual", kOSBooleanFalse);
		timing2->setObject("IsOverscanned", kOSBooleanFalse);
		timing2->setObject("HorizontalAttributes", horizontal2);
		timing2->setObject("VerticalAttributes", vertical2);
		timing2->setObject("ColorModes", colors);
		timings->setObject(timing2);
		setProperty("TimingElements", timings);
		setProperty("ColorElements", colors);
		negroni_fb_modes_on = true;
		IOLog("NEGRONI FB: modes: TimingElements 1440x3200 ID1=%u Hz (0x%llx) ID2=%u Hz (0x%llx), ColorElements RGB 8-bit, current mode "
		    "colour %u timing %u (negronifb_modes=1 negronifb_modehz=%u)\n", hz,
		    (unsigned long long)rate, hz2, (unsigned long long)rate2,
		    NEGRONI_FB_COLOR_ID, NEGRONI_FB_TIMING_ID, hz);
	} else {
		IOLog("NEGRONI FB: modes: not published (no memory)\n");
	}
	OSSafeReleaseNULL(timings);
	OSSafeReleaseNULL(colors);
	OSSafeReleaseNULL(timing);
	OSSafeReleaseNULL(horizontal);
	OSSafeReleaseNULL(vertical);
	OSSafeReleaseNULL(timing2);
	OSSafeReleaseNULL(horizontal2);
	OSSafeReleaseNULL(vertical2);
	OSSafeReleaseNULL(color);
}

void
AppleCLCD::vrrSetRate(uint32_t fps)
{
	uint64_t ticks = negroni_fb_us_abs(1000000ull / fps);

	fTickNominalAbs = ticks;
	fTickAbs = ticks;
	fStatLateAbs = ticks / 2;
	fTePeriodUs = 0;        /* measured again at the new rate */
	/* 0294: the tearcheck vsync_count for the new rate, as Android re-runs tearcheck_config */
	uint32_t lineNs = negroni_dpu_te_rate(fIntf, fps);
	if (lineNs != 0) {
		fTeLineNs = lineNs;
	}
	if (fRefreshTicks != 0) {
		fRefreshTicks = ticks;
		OSDictionary *refresh = OSDictionary::withCapacity(2);
		OSNumber *step = OSNumber::withNumber(ticks, 64);
		OSNumber *min = OSNumber::withNumber(1ULL, 32);
		if (refresh != NULL && step != NULL && min != NULL) {
			refresh->setObject("displayRefreshStepMachTime", step);
			refresh->setObject("displayMinRefreshInterval", min);
			setProperty("IOMFBDisplayRefresh", refresh);
		}
		OSSafeReleaseNULL(refresh);
		OSSafeReleaseNULL(step);
		OSSafeReleaseNULL(min);
	}
}

/*
 * Thread call: bring the panel to the wanted state until it is stable. The DCS writes sleep on
 * the DSI lock and wait for the MDP stream (NegroniBacklight.cpp), so they never run on the
 * vsync work loop or on backboardd's thread.
 */
void
AppleCLCD::vrrWork(void)
{
	for (;;) {
		IOLockLock(fLock);
		bool wantIdle = fVrrState == kNegroniVrrGoingIdle || fVrrState == kNegroniVrrIdle;
		if (wantIdle == fVrrApplied) {
			fVrrState = wantIdle ? kNegroniVrrIdle : kNegroniVrrActive;
			fVrrBusy = false;
			IOLockUnlock(fLock);
			return;
		}
		IOLockUnlock(fLock);

		bool lp = true;
		bool ready = negroni_backlight_panel_ready(&lp);
		lp = !fVrrHS && lp;
		uint64_t t0 = mach_absolute_time();
		int rc = 0;
		uint32_t sent = 0;
		if (wantIdle && !ready) {
			/* the display is off or there is no DSI: stay at the full rate */
			IOLockLock(fLock);
			if (fVrrState == kNegroniVrrGoingIdle) {
				fVrrState = kNegroniVrrActive;
				fLastSwapAbs = mach_absolute_time();
			}
			IOLockUnlock(fLock);
			continue;
		}
		if (fVrrMode == 2) {
			if (wantIdle) {
				rc = fVrrFps == 90 ?
				    negroni_dsi_dcs_set(negroni_vrr_switch_90, sizeof(negroni_vrr_switch_90), lp, &sent) :
				    negroni_dsi_dcs_set(negroni_vrr_switch_60, sizeof(negroni_vrr_switch_60), lp, &sent);
				if (rc == 0) {
					vrrSetRate(fVrrFps);
				}
			} else {
				if (ready) {
					rc = negroni_dsi_dcs_set(negroni_vrr_switch_120, sizeof(negroni_vrr_switch_120), lp, &sent);
				}
				vrrSetRate(120);
			}
		} else {
			if (wantIdle) {
				if (fVrrMode == 1) {
					uint8_t set[sizeof(negroni_vrr_minfps_set)];
					memcpy(set, negroni_vrr_minfps_set, sizeof(set));
					set[NEGRONI_VRR_MINFPS_EXT_OFF] = (uint8_t)fVrrExt;
					rc = negroni_dsi_dcs_set(set, sizeof(set), lp, &sent);
				}
				if (rc == 0) {
					negroni_dpu_wr(fIntf + INTF_TEAR_AUTOREFRESH_CONFIG, 1u << 31 | fVrrDiv);
				}
			} else {
				negroni_dpu_wr(fIntf + INTF_TEAR_AUTOREFRESH_CONFIG, NEGRONI_VRR_AR_ON_1);
				if (fVrrMode == 1 && ready) {
					rc = negroni_dsi_dcs_set(negroni_vrr_minfps_set, sizeof(negroni_vrr_minfps_set), lp, &sent);
				}
			}
		}
		uint64_t ms = negroni_fb_abs_us(mach_absolute_time() - t0) / 1000;
		IOLockLock(fLock);
		if (rc != 0) {
			fVrrDcsErrors++;
		}
		if (wantIdle && rc == 0) {
			fVrrApplied = true;
			fVrrIdleAt = mach_absolute_time();
			fVrrIdleCount++;
			IOLockUnlock(fLock);
			IOLog("NEGRONI FB VRR: idle %u Hz (hold 0x%02x, autorefresh 1/%u, %u DCS packets, %llu ms)\n",
			    fVrrFps, fVrrExt, fVrrDiv, sent, ms);
		} else if (wantIdle) {
			/*
			 * The switch failed: VRR off for this boot (a retry every idle period would reach
			 * 0250's three-failure DSI shutdown and take the brightness and the 0258 sleep DCS
			 * with it). The auto-refresh divider was not written. Close the Samsung key in
			 * case the set stopped inside it (best effort).
			 */
			fVrrState = kNegroniVrrActive;
			fVrrDisabled = true;
			fLastSwapAbs = mach_absolute_time();
			IOLockUnlock(fLock);
			if (rc != -1 && rc != -2) {
				static const uint8_t keyLock[3] = { 0xf0, 0xa5, 0xa5 };
				(void)negroni_dsi_dcs_write(keyLock, sizeof(keyLock), lp);
			}
			IOLog("NEGRONI FB VRR: idle switch failed (%d after %u packets): VRR off\n", rc, sent);
		} else {
			uint64_t idle = fVrrApplied ? mach_absolute_time() - fVrrIdleAt : 0;
			fVrrApplied = false;
			fVrrIdleTotalAbs += idle;
			IOLockUnlock(fLock);
			IOLog("NEGRONI FB VRR: active 120 Hz after %llu ms idle (%u DCS packets, %llu ms%s)\n",
			    negroni_fb_abs_us(idle) / 1000, sent, ms, rc != 0 ? ", DCS failed" : "");
		}
	}
}

/*
 * Held surfaces whose GPU copy is done (all: wait for each, at most NEGRONI_FB_GPU_WAIT_MS)
 * are given back to CoreAnimation. Work loop only.
 */
void
AppleCLCD::releaseBusy(bool all)
{
	for (uint32_t i = 0; i < NEGRONI_FB_GPU_BUSY; i++) {
		NegroniSurface *s = fBusy[i].surface;
		if (s == NULL) {
			continue;
		}
		if (all) {
			NegroniGPUFenceWait(fBusy[i].fence, NEGRONI_FB_GPU_WAIT_MS);
		} else if (!fenceGone(fBusy[i].fence)) {
			continue;
		}
		negroni_surface_hold(s, false);
		s->release();
		fBusy[i].surface = NULL;
	}
}

/* The surfaces of a presented frame stay held until fence (0: released now). Work loop only. */
void
AppleCLCD::keepBusy(NegroniSurface **held, uint32_t fence)
{
	for (uint32_t layer = 0; layer < NEGRONI_FB_LAYERS; layer++) {
		NegroniSurface *s = held[layer];
		uint32_t slot = NEGRONI_FB_GPU_BUSY;
		if (s == NULL) {
			continue;
		}
		for (uint32_t i = 0; fence != 0 && i < NEGRONI_FB_GPU_BUSY && slot == NEGRONI_FB_GPU_BUSY; i++) {
			if (fBusy[i].surface == NULL) {
				slot = i;
			}
		}
		if (slot == NEGRONI_FB_GPU_BUSY) {
			if (fence != 0 && !fenceGone(fence)) {
				NegroniGPUFenceWait(fence, NEGRONI_FB_GPU_COPY_WAIT_MS);
			}
			negroni_surface_hold(s, false);
			s->release();
			continue;
		}
		fBusy[slot].surface = s;
		fBusy[slot].fence = fence;
	}
}

void
AppleCLCD::addClient(IOMobileFramebufferUserClient *client)
{
	__atomic_add_fetch(&negroni_fb_clients_total, 1, __ATOMIC_RELAXED);
	negroni_log_append("zeus fb addclient\n", 18);
	IOLockLock(fLock);
	fClients->setObject(client);
	IOLockUnlock(fLock);
}

void
AppleCLCD::removeClient(IOMobileFramebufferUserClient *client)
{
	IOLockLock(fLock);
	unsigned int i = fClients->getNextIndexOfObject(client, 0);
	if (i != (unsigned int)-1) {
		fClients->removeObject(i);
	}
	IOLockUnlock(fLock);
	layersOwner(client, true);      /* 0398: the render server went away: its layers with it */
}

/*
 * 0398: the layers belong to the client that swaps them. Its close, or swaps from another client (a new
 * render server while another process keeps the framebuffer open), turn every layer off first, so no
 * layer of a dead render server stays on the panel or keeps its surface. SwapEnd / clientClose.
 */
void
AppleCLCD::layersOwner(IOMobileFramebufferUserClient *client, bool closing)
{
	bool reset;

	if (!fLayersKeep) {
		return;
	}
	IOLockLock(fLock);
	reset = closing ? fLyrOwner == client : fLyrOwner != client;
	if (reset) {
		fLyrOwner = closing ? NULL : client;
	}
	IOLockUnlock(fLock);
	if (reset) {
		layersReset();
	}
}

/* 0398: every layer off; the surfaces they held go back to their owners. */
void
AppleCLCD::layersReset(void)
{
	NegroniSurface *old[NEGRONI_FB_LAYERS];

	IOLockLock(fLock);
	memcpy(old, fLyrHold, sizeof(old));
	bzero(fLyrHold, sizeof(fLyrHold));
	bzero(fLyrId, sizeof(fLyrId));
	bzero(fLyrFence, sizeof(fLyrFence));
	IOLockUnlock(fLock);
	for (uint32_t layer = 0; layer < NEGRONI_FB_LAYERS; layer++) {
		if (old[layer] != NULL) {
			negroni_surface_hold(old[layer], false);
			old[layer]->release();
		}
	}
}

/*
 * 0398: rec (a SwapEnd) applied to the per-layer state; out = the whole picture as a swap record:
 * every layer that shows something in +0x54/+0x64/+0xc4 and +0x104, +0x108 cleared. fences: the
 * swap-time GPU fence of each layer this swap did not change (the one it was set with; the surface's
 * gpuFence names newer work by now). touched: the layers rec changed. Not in the work loop.
 */
void
AppleCLCD::layersMerge(const uint8_t *rec, uint8_t *out, uint32_t *fences, uint32_t *touched)
{
	uint32_t mask = get32(rec, 0x104) & ((1u << NEGRONI_FB_LAYERS) - 1), off = get32(rec, 0x108), all = 0;
	NegroniSurface *add[NEGRONI_FB_LAYERS] = {}, *old[NEGRONI_FB_LAYERS] = {};

	/* surface lookups outside fLock (the surface registry has a lock of its own) */
	for (uint32_t layer = 0; layer < NEGRONI_FB_LAYERS; layer++) {
		uint32_t id = get32(rec, 0x54 + 4 * layer);
		if ((mask & (1u << layer)) && !(off & (1u << layer)) && id != 0) {
			add[layer] = negroni_surface_copy(id);
			if (add[layer] != NULL) {
				negroni_surface_hold(add[layer], true);
			}
		}
	}
	memcpy(out, rec, NEGRONI_FB_SWAP_REC_SIZE);
	IOLockLock(fLock);
	for (uint32_t layer = 0; layer < NEGRONI_FB_LAYERS; layer++) {
		if (mask & (1u << layer)) {
			bool on = !(off & (1u << layer));
			old[layer] = fLyrHold[layer];
			fLyrHold[layer] = add[layer];
			fLyrId[layer] = on ? get32(rec, 0x54 + 4 * layer) : 0;
			fLyrFence[layer] = add[layer] != NULL ? add[layer]->gpuFence : 0;
			memcpy(fLyrA[layer], rec + 0x64 + 16 * layer, 16);
			memcpy(fLyrB[layer], rec + 0xc4 + 16 * layer, 16);
		}
		uint32_t id = fLyrId[layer];
		memcpy(out + 0x54 + 4 * layer, &id, 4);
		memcpy(out + 0x64 + 16 * layer, fLyrA[layer], 16);
		memcpy(out + 0xc4 + 16 * layer, fLyrB[layer], 16);
		fences[layer] = fLyrFence[layer];
		all |= id != 0 ? 1u << layer : 0;
	}
	IOLockUnlock(fLock);
	memcpy(out + 0x104, &all, 4);
	bzero(out + 0x108, 4);
	*touched = mask;
	for (uint32_t layer = 0; layer < NEGRONI_FB_LAYERS; layer++) {
		if (old[layer] != NULL) {
			negroni_surface_hold(old[layer], false);
			old[layer]->release();
		}
	}
}

static uint32_t
get32(const uint8_t *p, uint32_t off)
{
	uint32_t v;
	memcpy(&v, p + off, 4);
	return v;
}

static uint32_t negroni_fb_swaps_logged;
static uint64_t negroni_fb_swap_count;

/* Copy each enabled layer's surface into the panel memory (no scaling). */
/*
 * A swap only records the frame: copying 10 MB into the panel on every
 * swap (backboardd presents at up to 120 Hz) took the whole CPU. The vsync timer
 * shows the latest frame every fFlushTicks ticks (boot-arg negronifb_hz,
 * default 10 Hz).
 */
void
AppleCLCD::swap(const uint8_t *swapRec)
{
	static int zsrN;
	int zsr = __atomic_fetch_add(&zsrN, 1, __ATOMIC_RELAXED);
	if (zsr < 12) {
		char zl[200];
		int zc = snprintf(zl, sizeof(zl),
		    "zeus swaprec[%d] 50=%08x 54=%08x 58=%08x 5c=%08x 60=%08x 104=%08x 108=%08x 10c=%08x 110=%08x\n",
		    zsr, (unsigned)get32(swapRec, 0x50), (unsigned)get32(swapRec, 0x54),
		    (unsigned)get32(swapRec, 0x58), (unsigned)get32(swapRec, 0x5c),
		    (unsigned)get32(swapRec, 0x60), (unsigned)get32(swapRec, 0x104),
		    (unsigned)get32(swapRec, 0x108), (unsigned)get32(swapRec, 0x10c),
		    (unsigned)get32(swapRec, 0x110));
		negroni_log_append(zl, zc);
		if (zsr == 0) {
			int zo;
			for (zo = 0; zo < 0x140; zo += 32) {
				zc = snprintf(zl, sizeof(zl), "zeus swr %03x:", zo);
				for (int zi = 0; zi < 32; zi++) {
					zc += snprintf(zl + zc, sizeof(zl) - zc, " %02x", swapRec[zo + zi]);
				}
				negroni_log_append(zl, zc);
			}
			for (zo = 0x440; zo < 0x588; zo += 32) {
				zc = snprintf(zl, sizeof(zl), "zeus swr %03x:", zo);
				for (int zi = 0; zi < 32; zi++) {
					zc += snprintf(zl + zc, sizeof(zl) - zc, " %02x", swapRec[zo + zi]);
				}
				negroni_log_append(zl, zc);
			}
		}
	}
	NegroniSurface *held[NEGRONI_FB_LAYERS] = {}, *dropped[NEGRONI_FB_LAYERS];
	uint8_t merged[NEGRONI_FB_SWAP_REC_SIZE];
	uint32_t keptFences[NEGRONI_FB_LAYERS] = {}, touched = ~0u;
	const uint8_t *rec = swapRec;
	if (fLayersKeep) {
		/* 0398: the whole picture (this swap's layers and the ones it left as they were) */
		layersMerge(swapRec, merged, keptFences, &touched);
		rec = merged;
	}
	uint32_t mask = get32(rec, 0x104);
	NegroniSurface *zc = zeroCopySurface(rec);       /* retained, or NULL */
	bool gpu = zc == NULL && NegroniGPUPresentReady() && mask != 0;

	if (fZCReady) {
		/* every display slot must catch up with these rows before it is shown again (0234) */
		bool part = rec[0x260] != 0;
		int64_t y0 = (int32_t)get32(rec, 0x254), y1 = y0 + (int32_t)get32(rec, 0x25c);
		y0 = y0 < 0 ? 0 : y0;
		y1 = y1 > (int64_t)fLogicalH ? (int64_t)fLogicalH : y1;
		negroni_surface_slots_dirty(part ? (int32_t)(y0 < y1 ? y0 : 0) : -1, part ? (int32_t)(y0 < y1 ? y1 : 0) : -1);
	}
	if (zc != NULL) {
		held[0] = zc;           /* held in use from now until the engine shows another frame */
		negroni_surface_hold(zc, true);
	}
	/* a frame of GPU-rendered layers only: each surface held until the GPU copied it */
	for (uint32_t layer = 0; gpu && layer < NEGRONI_FB_LAYERS; layer++) {
		uint32_t id = get32(rec, 0x54 + 4 * layer);
		if (!(mask & (1u << layer)) || id == 0) {
			continue;
		}
		held[layer] = negroni_surface_copy(id);
		gpu = held[layer] != NULL && held[layer] != fSurface && held[layer]->gpuFence != 0;
	}
	for (uint32_t layer = 0; zc == NULL && layer < NEGRONI_FB_LAYERS; layer++) {
		if (held[layer] != NULL && !gpu) {
			OSSafeReleaseNULL(held[layer]);
		} else if (held[layer] != NULL) {
			negroni_surface_hold(held[layer], true);
		}
	}
	/* 0254: the newest GPU fence of the frame's surfaces; the tick shows the frame once it is done */
	/*
	 * Swap-time fences are the right ones: CoreAnimation renders into a surface again only after
	 * SwapWait said its swap is on screen, so no later GPU write to it is for this frame. The
	 * surface's gpuFence moves on with every submission that lists it (Turnip lists every buffer
	 * of the device), so at copy time it names unrelated newer work.
	 */
	uint32_t pendFence = 0, pendSurface = 0, pendFences[NEGRONI_FB_LAYERS] = {};
	for (uint32_t layer = 0; layer < NEGRONI_FB_LAYERS; layer++) {
		uint32_t id = get32(rec, 0x54 + 4 * layer);
		if (!(mask & (1u << layer)) || id == 0) {
			continue;
		}
		NegroniSurface *s = held[layer] != NULL ? held[layer] : negroni_surface_copy(id);
		/* 0398: a layer this swap left as it was: the fence it was set with */
		uint32_t f = s == NULL ? 0 : (touched & (1u << layer)) ? s->gpuFence : keptFences[layer];
		if (s != NULL && s != fSurface) {
			pendFences[layer] = f;
		}
		if (s != NULL && s != fSurface && f != 0 &&
		    (pendFence == 0 || (int32_t)(f - pendFence) > 0)) {
			pendFence = f;
			pendSurface = s->id;
		}
		if (s != held[layer]) {
			OSSafeReleaseNULL(s);
		}
	}
	IOLockLock(fLock);
	if (fDirty && !fOldValid && !fPendZC && zc == NULL && fPendFence != 0 && !NegroniGPUFenceDone(fPendFence)) {
		/* 0254: the frame before waits for its fence: kept, shown if its fence passes first */
		memcpy(fOld, fPending, NEGRONI_FB_SWAP_REC_SIZE);
		memcpy(fOldHold, fPendHold, sizeof(fOldHold));
		bzero(fPendHold, sizeof(fPendHold));
		fOldFence = fPendFence;
		fOldFenceSurface = fPendFenceSurface;
		memcpy(fOldFences, fPendFences, sizeof(fOldFences));
		fOldValid = true;
	}
	memcpy(fPending, rec, NEGRONI_FB_SWAP_REC_SIZE);
	memcpy(dropped, fPendHold, sizeof(dropped));    /* a frame replaced before it was shown */
	memcpy(fPendHold, held, sizeof(fPendHold));
	fPendGPU = gpu;
	fPendZC = zc != NULL;
	fPendFence = pendFence;
	fPendFenceSurface = pendSurface;
	memcpy(fPendFences, pendFences, sizeof(fPendFences));
	fEndedID = get32(rec, 0x50);
	if (fPowerOff) {
		fPresentedID = fEndedID;        /* nothing is shown while off: SwapWait must not wait */
		IOLockWakeup(fLock, &fPresentedID, true);               /* oc: swapWait sleepers */
	}
	fDirty = true;
	fLastSwapAbs = mach_absolute_time();
	vrrWakeLocked();                /* 0259: activity: back to the full rate */
	IOLockUnlock(fLock);
	for (uint32_t layer = 0; layer < NEGRONI_FB_LAYERS; layer++) {
		if (dropped[layer] != NULL) {
			negroni_surface_hold(dropped[layer], false);
			dropped[layer]->release();
		}
	}
	__atomic_fetch_add(&fStatSwaps, 1, __ATOMIC_RELAXED);
	__atomic_fetch_add(&negroni_gpu_ui_swaps, 1, __ATOMIC_RELAXED);     /* 0286 */
	if ((++negroni_fb_swap_count % 1000) == 0) {
		IOLog("NEGRONI FB: %llu swaps\n", negroni_fb_swap_count);
	}
}

/*
 * GPU status badge in the top-right corner (negroni_adreno.c sets text and
 * colour): white 8x16 console glyphs at 3x on a coloured box, drawn last so
 * every frame iOS presents carries it.
 */
static void
negroni_draw_text_badge(uintptr_t pixels, uint32_t rowBytes, uint32_t width, uint32_t height,
    const char *text, uint32_t color, int top)
{
	const int scale = 3, pad = 12;
	size_t n = strnlen(text, 24);
	int bw = (int)n * 8 * scale + 2 * pad, bh = 16 * scale + 2 * pad;
	int x0 = (int)width - bw - 24;

	if (n == 0 || x0 < 0 || top + bh > (int)height) {
		return;
	}
	for (int y = 0; y < bh; y++) {
		uint32_t *row = (uint32_t *)(pixels + (uint64_t)(top + y) * rowBytes) + x0;
		for (int x = 0; x < bw; x++) {
			uint32_t c = color;
			int gx = x - pad, gy = y - pad;
			if (gx >= 0 && gy >= 0 && gy < 16 * scale && gx < (int)n * 8 * scale) {
				unsigned char ch = (unsigned char)text[gx / (8 * scale)];
				unsigned char bits = iso_font[ch * 16 + gy / scale];
				if (bits & (1u << ((gx / scale) % 8))) {
					c = 0x00ffffff;
				}
			}
			row[x] = c;
		}
	}
}

/*
 * negronifb_clockshift=N: move the left ear of the status bar (rows 0..N_ROWS, the
 * left half: only the clock is there) N pixels to the right, so the clock clears the
 * punch-hole camera; the rest of the picture is untouched. Done after each copy.
 */
static int negroni_clock_shift = -1;
static int negroni_clock_rows_arg = -1;

/* 0256: the strip the shift moves, in panel rows: the status bar only (negronifb_clockrows). */
static uint32_t
negroni_clock_rows(void)
{
	if (negroni_clock_rows_arg < 0) {
		negroni_clock_rows_arg = NEGRONI_FB_CLOCK_ROWS;
		PE_parse_boot_argn("negronifb_clockrows", &negroni_clock_rows_arg, sizeof(negroni_clock_rows_arg));
		if (negroni_clock_rows_arg < 1 || negroni_clock_rows_arg > 300) {
			negroni_clock_rows_arg = NEGRONI_FB_CLOCK_ROWS;
		}
	}
	return (uint32_t)negroni_clock_rows_arg;
}

/* 0391: the first panel row of the clock band (0 with negronifb_clockband=0) */
static int negroni_clock_band = -1;

static bool
negroni_clock_band_on(void)
{
	if (negroni_clock_band < 0) {
		negroni_clock_band = 1;
		PE_parse_boot_argn("negronifb_clockband", &negroni_clock_band, sizeof(negroni_clock_band));
		negroni_clock_band = negroni_clock_band != 0;
		IOLog("NEGRONI FB: 0391 clock shift %s\n", negroni_clock_band ? "on panel rows 34..80 only (the clock's rows; "
		    "content under the status bar below them stays in place)" : "on the whole strip (negronifb_clockband=0)");
	}
	return negroni_clock_band != 0;
}

static uint32_t
negroni_clock_top(void)
{
	return negroni_clock_band_on() && negroni_clock_rows() > NEGRONI_FB_CLOCK_BAND_TOP ? NEGRONI_FB_CLOCK_BAND_TOP : 0;
}

/* 0391: the box shift fits this row width (n <= box width, box end + n <= half the row) */
static bool
negroni_clock_box(uint32_t width, uint32_t n)
{
	return negroni_clock_band_on() && n <= NEGRONI_FB_CLOCK_BOX_RIGHT - NEGRONI_FB_CLOCK_BOX_LEFT &&
	       NEGRONI_FB_CLOCK_BOX_RIGHT + n <= width / 2;
}

/* 0430: panel memory (fPixels, write-combined) faults on unaligned wide accesses: copy in 4-byte
 * pixel units (and a byte tail when a pointer is not 4-byte aligned); moves use byte units. */
static void
negroni_fb_copy(void *dst, const void *src, size_t bytes)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	if ((((uintptr_t)d | (uintptr_t)s) & 3u) == 0) {
		size_t n = bytes >> 2;
		volatile uint32_t *dw = (volatile uint32_t *)d;
		const volatile uint32_t *sw = (const volatile uint32_t *)s;
		for (size_t i = 0; i < n; i++) {
			dw[i] = sw[i];
		}
		d += n << 2;
		s += n << 2;
		bytes &= 3u;
	}
	while (bytes--) {
		*d++ = *s++;
	}
}

static void
negroni_fb_move(void *dst, const void *src, size_t bytes)
{
	volatile uint8_t *d = (volatile uint8_t *)dst;
	const volatile uint8_t *s = (const volatile uint8_t *)src;
	if ((uintptr_t)d <= (uintptr_t)s) {
		for (size_t i = 0; i < bytes; i++) {
			d[i] = s[i];
		}
	} else {
		for (size_t i = bytes; i-- > 0;) {
			d[i] = s[i];
		}
	}
}

/* 0391: one band row shifted in place (row = panel pixels of one row; box or the 0256 half-row shift with edge fill) */
static void
negroni_clock_row_inplace(uint32_t *row, uint32_t width, uint32_t n, const uint32_t *fillFrom)
{
	uint32_t half = width / 2;
	if (negroni_clock_box(width, n)) {
		uint32_t tmp[400];
		negroni_fb_copy(tmp, row + NEGRONI_FB_CLOCK_BOX_RIGHT, (size_t)n * 4);
		negroni_fb_move(row + NEGRONI_FB_CLOCK_BOX_LEFT + n, row + NEGRONI_FB_CLOCK_BOX_LEFT,
		    (size_t)(NEGRONI_FB_CLOCK_BOX_RIGHT - NEGRONI_FB_CLOCK_BOX_LEFT) * 4);
		negroni_fb_copy(row + NEGRONI_FB_CLOCK_BOX_LEFT, tmp, (size_t)n * 4);
		return;
	}
	uint32_t edge = row[0];         /* the status bar's own colour at its left edge */
	negroni_fb_move(row + n, row, (size_t)(half - n) * 4);
	for (uint32_t x = 0; x < n; x++) {
		row[x] = fillFrom != NULL ? fillFrom[half - n + x] : edge;
	}
}

/* the row after the band: with the band, the 0391 bottom (or negronifb_clockrows when that is lower) */
static uint32_t
negroni_clock_bottom(void)
{
	uint32_t rows = negroni_clock_rows();
	return negroni_clock_band_on() && rows > NEGRONI_FB_CLOCK_BAND_BOTTOM ? NEGRONI_FB_CLOCK_BAND_BOTTOM : rows;
}

/* The shift in panel pixels (0: off), parsed once (0256: also before the first shift). */
static uint32_t
negroni_clock_shift_px(void)
{
	if (negroni_clock_shift < 0) {
		negroni_clock_shift = 0;
		PE_parse_boot_argn("negronifb_clockshift", &negroni_clock_shift, sizeof(negroni_clock_shift));
		if (negroni_clock_shift < 0 || negroni_clock_shift > 400) {
			negroni_clock_shift = 0;
		}
	}
	return (uint32_t)negroni_clock_shift;
}

static void
negroni_shift_clock(uintptr_t pixels, uint32_t rowBytes, uint32_t width, uint32_t height)
{
	const uint32_t rows = negroni_clock_bottom(), top = negroni_clock_top();
	uint32_t n = negroni_clock_shift_px(), half = width / 2;
	if (n == 0 || n >= half || rows > height || top >= rows) {
		return;
	}
	for (uint32_t y = top; y < rows; y++) {
		negroni_clock_row_inplace((uint32_t *)(pixels + (uint64_t)y * rowBytes), width, n, NULL);
	}
}

static int negroni_badges = -1;

/* The GPU / Wi-Fi status badges are drawn only with boot-arg negronibadge=1. */
static void
negroni_draw_badge(uintptr_t pixels, uint32_t rowBytes, uint32_t width, uint32_t height)
{
	if (negroni_badges < 0) {
		negroni_badges = 0;
		PE_parse_boot_argn("negronibadge", &negroni_badges, sizeof(negroni_badges));
	}
	if (!negroni_badges) {
		return;
	}
	negroni_draw_text_badge(pixels, rowBytes, width, height, negroni_gpu_badge, negroni_gpu_badge_color, 96);
	negroni_draw_text_badge(pixels, rowBytes, width, height, negroni_wifi_badge, negroni_wifi_badge_color, 96 + 84);
}


/*
 * 0351: under-display fingerprint highlight (negronifp_hl, default 0).
 * The optical sensor needs a bright, known picture above it while it captures: on Android
 * the HWC draws a "pressed icon" (a filled disc) at the sensor position and the panel goes to
 * HBM (oplus_onscreenfingerprint.c: fp_type 0x88 = optical new solution, no local HBM, so the
 * whole panel's HBM is used: DCS 0x53 = 0xE0, 0x51 = 0x0EFF inside the F0 5A5A / A5A5 unlock,
 * live.dts 33140 qcom,mdss-dsi-hbm-on-command of timing@fhd_sdc_120). The HAL waits for the
 * frame with the icon to be on the panel ("ui ready", oplus_ofp_hbm_on_period = 2 TEs) before
 * it captures.
 *   negronifp_hl=1  draw the disc after every copy into the panel memory and send the HBM-on
 *                   set once (thread call: DSI writes sleep); =2 draw only; =0 off
 *   negronifp_hl_x=N negronifp_hl_y=N negronifp_hl_r=N  centre and radius in panel pixels
 *                   (defaults 540, 2080, 95 [I]: no stock value found in the DT or images;
 *                   the stock location is the runtime property
 *                   persist.vendor.fingerprint.optical.sensorlocation read by libgf_hal_G7.so)
 * Frames the display engine shows itself (zero-copy, 0234) are not touched.
 */
extern "C" int negroni_dsi_dcs_write(const uint8_t *buf, uint32_t len, bool lp);  /* NegroniBacklight.cpp (0250) */
extern "C" int negroni_fp_hbm(bool on);                                           /* for later stages */

static int negroni_fp_hl = -1;
static int negroni_fp_hl_x = 540, negroni_fp_hl_y = 2080, negroni_fp_hl_r = 95;
static bool negroni_fp_hbm_state;
static uint64_t negroni_fp_hl_frames;

/*
 * 0354: the highlight is no longer drawn from boot. What is shown (negroni_fp_hl_show):
 *   0  nothing (default: the phone unlocked, or no negronifp_hl, or no capture)
 *   1  the lock-screen glyph: two thin rings at the sensor position in a fixed dim grey (0x505050; a
 *      fixed colour, not a blend, so a re-copy or a re-draw of the same frame changes nothing), no
 *      fill, no HBM. Shown while kern.negroni_fp_ui = 1 (userland/fp/negroni-fpd sets it from the
 *      SpringBoard lock state: locked and the screen on).
 *   2  the capture disc: the filled white disc of 0351, only while 0353's capture window is open
 *      (negroni_fp_capture_window(true) .. (false), 2 s safety timeout) AND a finger is down inside
 *      the circle (negroni_touch.c reports every finger to negroni_fp_touch). The HBM DCS set goes
 *      with the capture (negroni_fp.c), not with the drawing.
 * The drawing happens at each present (after the GPU copy, as the badges) and at once when the state
 * changes (negroni_fp_overlay_update: the lock screen is static, so a present may not come). The
 * pixels under the direct drawing are saved and put back when the overlay goes away, unless a
 * present came in between (then the next frame simply carries no overlay). All drawing and all
 * state changes run under negroni_fp_lock (the sysctl, the touch thread, fp_thread and the work
 * loop's presentFinish call in). No per-frame cost when nothing is shown: present() does not wait
 * on the copy fence for the highlight.
 * Known limits [I]: (a) the restore uses the present counter: a present that did not rewrite the
 * area (a partial copy, a dbuf flip of an older frame) makes the restore put back a stale
 * (2r+1)^2 patch for one frame; (b) a frame copied while a direct drawing holds the lock gets its
 * overlay only at the next state change or present (one frame without the glyph); (c) no direct
 * drawing on the frame the engine shows under zero-copy.
 */
static int negroni_fp_ui;                 /* kern.negroni_fp_ui: 0 hidden, 1 glyph */
static bool negroni_fp_cap_open;          /* 0353 capture window */
static uint64_t negroni_fp_cap_deadline;  /* mach time; the window closes itself after 2 s */
static uint32_t negroni_fp_fingers;       /* touch ids inside the circle */
static int negroni_fp_shown;              /* what the panel memory holds now (0/1/2) */
static uint64_t negroni_fp_shown_frame;   /* negroni_fp_hl_frames when it was drawn directly */
static uint32_t *negroni_fp_save;         /* pixels under a direct drawing, (2r+1)^2; allocated once with the lock */
static IOLock *negroni_fp_lock;           /* one lock around every drawing and every state change */
static int negroni_fp_init_state;         /* 0 not yet, 1 in progress, 2 done */
static uint32_t negroni_fp_direct, negroni_fp_restores;
#define NEGRONI_FP_GLYPH_PX 0xff505050u   /* the glyph colour: a fixed dim grey (idempotent over re-copies) */
extern "C" void negroni_fp_overlay_update(void);
extern "C" int negroni_fp_finger_down(void);
extern "C" void negroni_fp_ui_set(int v);
extern "C" void negroni_fp_capture_window(bool on);
extern "C" void negroni_fp_touch(int finger, int down, int x, int y);

/* live.dts 33140/33139: {type, last, vc, ack, wait ms, len hi, len lo, payload...} per packet */
static const uint8_t negroni_fp_hbm_on[] = {
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x00, 0x08, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0x53, 0xe0,
	0x39, 0x00, 0x00, 0x00, 0x08, 0x00, 0x03, 0x51, 0x0e, 0xff,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x01, 0xbd,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xbd, 0x02,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x02, 0xb9, 0x65,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x07, 0x65, 0x00, 0xac, 0x00, 0xac, 0x00, 0xac,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
};
static const uint8_t negroni_fp_hbm_off[] = {
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0x53, 0x28,
	0x39, 0x00, 0x00, 0x00, 0x08, 0x00, 0x03, 0x51, 0x06, 0x9f,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x00, 0x01, 0xbd,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xbd, 0x02,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0xb0, 0x02, 0xb9, 0x65,
	0x39, 0x00, 0x00, 0x40, 0x00, 0x00, 0x07, 0x65, 0x01, 0x5e, 0x01, 0x5e, 0x01, 0x5e,
	0x15, 0x00, 0x00, 0x40, 0x00, 0x00, 0x02, 0xf7, 0x0f,
	0x39, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xf0, 0xa5, 0xa5,
};

/* Send a DT-format command set, each packet one DCS write in HS mode, the wait byte honoured. */
static int
negroni_fp_send_set(const uint8_t *set, uint32_t len, uint32_t *sent)
{
	uint32_t i = 0, n = 0;
	int rc = 0;
	while (i + 7 <= len && rc == 0) {
		uint8_t type = set[i], wait = set[i + 4];
		uint32_t plen = (uint32_t)set[i + 5] << 8 | set[i + 6];
		if (plen == 0 || i + 7 + plen > len || (type != 0x05 && type != 0x15 && type != 0x39)) {
			rc = -4;
			break;
		}
		rc = negroni_dsi_dcs_write(set + i + 7, plen, false);
		if (rc == 0) {
			n++;
			if (wait != 0) {
				IOSleep(wait);
			}
		}
		i += 7 + plen;
	}
	*sent = n;
	return rc;
}

static int negroni_fp_hl_mode(void);

/* Thread context (0250: the DSI write sleeps on its lock). 0354: mode 2 = disc without HBM: no DCS. */
extern "C" int
negroni_fp_hbm(bool on)
{
	uint32_t sent = 0;
	if (negroni_fp_hl_mode() == 2) {
		IOLog("NEGRONI FP HL: panel HBM %s skipped (negronifp_hl=2: disc only)\n", on ? "on" : "off");
		return 0;
	}
	int rc = on ? negroni_fp_send_set(negroni_fp_hbm_on, sizeof(negroni_fp_hbm_on), &sent)
	    : negroni_fp_send_set(negroni_fp_hbm_off, sizeof(negroni_fp_hbm_off), &sent);
	if (rc == 0) {
		negroni_fp_hbm_state = on;
	}
	IOLog("NEGRONI FP HL: panel HBM %s: %s (%u packets)\n", on ? "on" : "off", rc == 0 ? "ok" : "failed", sent);
	return rc;
}

static int
negroni_fp_hl_mode(void)
{
	int st = __atomic_load_n(&negroni_fp_init_state, __ATOMIC_ACQUIRE);
	if (st == 2) {
		return negroni_fp_hl;
	}
	if (st == 1 || !__atomic_compare_exchange_n(&negroni_fp_init_state, &st, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		while (__atomic_load_n(&negroni_fp_init_state, __ATOMIC_ACQUIRE) != 2) {
			delay(10);              /* another thread parses the boot-args and makes the lock */
		}
		return negroni_fp_hl;
	}
	{
		negroni_fp_hl = 0;
		PE_parse_boot_argn("negronifp_hl", &negroni_fp_hl, sizeof(negroni_fp_hl));
		PE_parse_boot_argn("negronifp_hl_x", &negroni_fp_hl_x, sizeof(negroni_fp_hl_x));
		PE_parse_boot_argn("negronifp_hl_y", &negroni_fp_hl_y, sizeof(negroni_fp_hl_y));
		PE_parse_boot_argn("negronifp_hl_r", &negroni_fp_hl_r, sizeof(negroni_fp_hl_r));
		if (negroni_fp_hl < 0 || negroni_fp_hl > 2 || negroni_fp_hl_r < 4 || negroni_fp_hl_r > 400) {
			negroni_fp_hl = 0;
		}
		negroni_fp_lock = IOLockAlloc();
		if (negroni_fp_lock == NULL) {
			negroni_fp_hl = 0;
		}
		if (negroni_fp_hl) {
			const size_t n = (size_t)(2 * negroni_fp_hl_r + 1) * (2 * negroni_fp_hl_r + 1) * 4;
			negroni_fp_save = (uint32_t *)IOMalloc(n);      /* once: r is fixed from here on */
		}
		if (negroni_fp_hl) {
			IOLog("NEGRONI FP HL: highlight allowed (mode %d): disc at %d,%d radius %d panel px; "
			    "glyph while kern.negroni_fp_ui=1, disc while a capture has a finger%s\n", negroni_fp_hl,
			    negroni_fp_hl_x, negroni_fp_hl_y, negroni_fp_hl_r, negroni_fp_hl == 1 ? ", panel HBM in the capture" : "");
		}
	}
	__atomic_store_n(&negroni_fp_init_state, 2, __ATOMIC_RELEASE);
	return negroni_fp_hl;
}

/* What the overlay shows now: 0 nothing, 1 glyph, 2 capture disc. */
static int
negroni_fp_hl_show(void)
{
	if (negroni_fp_hl_mode() == 0) {
		return 0;
	}
	if (negroni_fp_cap_open) {
		if (mach_absolute_time() > negroni_fp_cap_deadline) {
			negroni_fp_cap_open = false;
			IOLog("NEGRONI FP HL: capture window timed out (2 s)\n");
		} else if (negroni_fp_fingers != 0) {
			return 2;
		}
	}
	return negroni_fp_ui == 1 ? 1 : 0;
}

/*
 * what == 2: a filled white disc; what == 1: two thin rings (2 px) at r and at 0.55 r in the fixed dim grey.
 * save != NULL: the pixels before the drawing go there ((2r+1)^2, row-major from cx-r, cy-r).
 */
static void
negroni_fp_paint(uintptr_t pixels, uint32_t rowBytes, uint32_t width, uint32_t height, int what, uint32_t *save)
{
	const int cx = negroni_fp_hl_x, cy = negroni_fp_hl_y, r = negroni_fp_hl_r;
	const int r2 = r * r, ri = (r - 2) * (r - 2);
	const int rb = (r * 55) / 100, rb2 = rb * rb, rbi = (rb - 2) * (rb - 2);
	for (int y = cy - r; y <= cy + r; y++) {
		if (y < 0 || y >= (int)height) {
			continue;
		}
		uint32_t *row = (uint32_t *)(pixels + (uint64_t)y * rowBytes);
		const int dy = y - cy;
		for (int x = cx - r; x <= cx + r; x++) {
			if (x < 0 || x >= (int)width) {
				continue;
			}
			const int dx = x - cx, d2 = dx * dx + dy * dy;
			if (save != NULL) {
				save[(y - (cy - r)) * (2 * r + 1) + (x - (cx - r))] = row[x];
			}
			if (what == 2) {
				if (d2 <= r2) {
					row[x] = 0xffffffffu;
				}
			} else if ((d2 <= r2 && d2 >= ri) || (d2 <= rb2 && d2 >= rbi)) {
				row[x] = NEGRONI_FP_GLYPH_PX;
			}
		}
	}
}

/* at each present, after the copy: the panel memory holds a fresh frame, nothing to save */
static void
negroni_fp_draw_highlight(uintptr_t pixels, uint32_t rowBytes, uint32_t width, uint32_t height)
{
	if (negroni_fp_hl_mode() == 0) {
		return;
	}
	IOLockLock(negroni_fp_lock);
	int what = negroni_fp_hl_show();
	if (what == 0 || pixels == 0) {
		negroni_fp_shown = 0;
	} else {
		negroni_fp_paint(pixels, rowBytes, width, height, what, NULL);
		negroni_fp_shown = what;
	}
	IOLockUnlock(negroni_fp_lock);
}

/* present(): one count per frame on the panel memory path (the restore's "no present since" test) */
static inline void
negroni_fp_present_tick(void)
{
	negroni_fp_hl_frames++;
}

/*
 * Direct drawing on a state change (any thread; the lock screen may present no frame). Not while
 * the pipes fetch a framebuffer (zero-copy; that frame is not in the panel memory): the next copy
 * draws it. The previous direct drawing is restored first when no present came after it.
 */
extern "C" void
negroni_fp_overlay_update(void)
{
	AppleCLCD *fb = negroni_fb_main;
	if (fb == NULL || fb->fPixels == 0 || negroni_fp_hl_mode() == 0) {
		return;
	}
	IOLockLock(negroni_fp_lock);
	int what = negroni_fp_hl_show();
	if (what == negroni_fp_shown) {
		IOLockUnlock(negroni_fp_lock);
		return;
	}
	const int r = negroni_fp_hl_r;
	if (fb->fZCActive) {
		negroni_fp_shown = 0;           /* that picture is not ours to touch; the next copy draws */
		IOLockUnlock(negroni_fp_lock);
		return;
	}
	uintptr_t px = fb->fPixels;
	uint32_t rb = fb->fRowBytes, w = fb->fWidth, h = fb->fHeight;
	/* put the saved pixels back when they are still the picture under the drawing */
	if (negroni_fp_shown != 0 && negroni_fp_save != NULL && negroni_fp_shown_frame == negroni_fp_hl_frames) {
		const int cx = negroni_fp_hl_x, cy = negroni_fp_hl_y;
		for (int y = cy - r; y <= cy + r; y++) {
			if (y < 0 || y >= (int)h) {
				continue;
			}
			uint32_t *row = (uint32_t *)(px + (uint64_t)y * rb);
			for (int x = cx - r; x <= cx + r; x++) {
				if (x >= 0 && x < (int)w) {
					row[x] = negroni_fp_save[(y - (cy - r)) * (2 * r + 1) + (x - (cx - r))];
				}
			}
		}
		negroni_fp_restores++;
	}
	negroni_fp_shown = 0;
	if (what != 0) {
		negroni_fp_paint(px, rb, w, h, what, negroni_fp_save);
		negroni_fp_shown = what;
		negroni_fp_shown_frame = negroni_fp_hl_frames;
		negroni_fp_direct++;
	}
	uint32_t fingers = negroni_fp_fingers, direct = negroni_fp_direct, restores = negroni_fp_restores;
	bool open = negroni_fp_cap_open;
	int ui = negroni_fp_ui;
	IOLockUnlock(negroni_fp_lock);
	IOLog("NEGRONI FP HL: overlay %s (ui %d, capture %s, fingers %#x; direct %u, restores %u, frames %llu)\n",
	    what == 2 ? "capture disc" : what == 1 ? "lock-screen glyph" : "off", ui, open ? "open" : "closed",
	    fingers, direct, restores, negroni_fp_hl_frames);
}

/* kern.negroni_fp_ui (negroni_fp.c sysctl; negroni-fpd writes it from the SpringBoard lock state) */
extern "C" void
negroni_fp_ui_set(int v)
{
	if (negroni_fp_hl_mode() == 0) {
		return;
	}
	IOLockLock(negroni_fp_lock);
	negroni_fp_ui = v ? 1 : 0;
	IOLockUnlock(negroni_fp_lock);
	negroni_fp_overlay_update();
}

/* 0353's capture: the window in which a finger on the sensor shows the disc */
extern "C" void
negroni_fp_capture_window(bool on)
{
	if (negroni_fp_hl_mode() == 0) {
		return;
	}
	IOLockLock(negroni_fp_lock);
	if (on) {
		clock_interval_to_deadline(2000, kMillisecondScale, &negroni_fp_cap_deadline);
	}
	negroni_fp_cap_open = on;
	IOLockUnlock(negroni_fp_lock);
	negroni_fp_overlay_update();
}

/*
 * negroni_touch.c: every finger report (down = 1 on down and move, 0 on up), panel pixels. The
 * fingers are tracked in every mode (0353's capture needs the finger with negronifp_hl=0 too);
 * only the drawing is gated by negronifp_hl.
 */
extern "C" void
negroni_fp_touch(int finger, int down, int x, int y)
{
	if (finger < 0 || finger > 31) {
		return;
	}
	(void)negroni_fp_hl_mode();     /* parses x, y, r and makes the lock */
	const int dx = x - negroni_fp_hl_x, dy = y - negroni_fp_hl_y, r = negroni_fp_hl_r;
	uint32_t bit = 1u << finger, now = (down && dx * dx + dy * dy <= r * r) ? bit : 0;
	bool changed, open;
	IOLockLock(negroni_fp_lock);
	uint32_t before = negroni_fp_fingers;
	negroni_fp_fingers = (before & ~bit) | now;
	changed = negroni_fp_fingers != before;
	open = negroni_fp_cap_open;
	IOLockUnlock(negroni_fp_lock);
	if (changed && open) {
		negroni_fp_overlay_update();
	}
}

extern "C" int
negroni_fp_finger_down(void)
{
	return __atomic_load_n(&negroni_fp_fingers, __ATOMIC_ACQUIRE) != 0;
}


/* 0398: a frame (a merged swap record) of two or more layers, none of them the panel memory itself */
bool
AppleCLCD::composeFrame(const uint8_t *rec)
{
	uint32_t mask = get32(rec, 0x104), n = 0;
	bool scaled = false;

	if (!fLayersKeep) {
		return false;
	}
	for (uint32_t layer = 0; layer < NEGRONI_FB_LAYERS; layer++) {
		uint32_t id = get32(rec, 0x54 + 4 * layer);
		if (!(mask & (1u << layer)) || id == 0) {
			continue;
		}
		if (fSurface != NULL && id == fSurface->id) {
			return false;
		}
		/* 0445: CoreAnimation's layer surfaces are 1125x2436 while the swap's display rect is
		 * 1440x3200 (the panel). The single-layer copy path is 1:1 and clamps to the surface
		 * size, so it scaled nothing and left the right 315 px and bottom 764 px of the panel
		 * unpainted (old console text stayed visible there = the text showing through the UI). */
		const uint8_t *a = rec + 0x64 + 16 * layer, *b = rec + 0xc4 + 16 * layer;
		int32_t aw = (int32_t)get32(a, 8), ah = (int32_t)get32(a, 12);
		int32_t bw = (int32_t)get32(b, 8), bh = (int32_t)get32(b, 12);
		if (aw > 0 && ah > 0 && bw > 0 && bh > 0 && (aw != bw || ah != bh)) {
			scaled = true;
		}
		n++;
	}
	return n > 1 || (n == 1 && scaled);
}

/* 0398: one line per layer configuration the composition cannot take (8 at most) */
void
AppleCLCD::composeRefuse(uint32_t layer, NegroniSurface *s, uint32_t key, const char *why)
{
	for (uint32_t i = 0; i < fLyrRefusedN; i++) {
		if (fLyrRefused[i] == key) {
			return;
		}
	}
	if (fLyrRefusedN >= sizeof(fLyrRefused) / sizeof(fLyrRefused[0])) {
		return;
	}
	fLyrRefused[fLyrRefusedN++] = key;
	IOLog("NEGRONI FB: 0398 layer %u not composed: %s (surface %u %ux%u fmt 0x%x bpe %u planes %u); the frame "
	    "is composed without it\n", layer, why, s->id, s->width, s->height, s->pixelFormat, s->bytesPerElement,
	    s->planeCount);
}

/* premultiplied source-over: s over d, per 8-bit channel */
static inline uint32_t
negroni_over(uint32_t s, uint32_t d)
{
	uint32_t a = s >> 24, ia, o = 0;

	if (a == 255) {
		return s;
	}
	if (s == 0) {
		return d;
	}
	ia = 255 - a;
	for (uint32_t c = 0; c < 32; c += 8) {
		uint32_t v = ((s >> c) & 0xff) + (((d >> c) & 0xff) * ia + 127) / 255;
		o |= (v > 255 ? 255 : v) << c;
	}
	return o;
}

/* 0398: one layer of a composed frame */
struct NegroniComposeLayer {
	NegroniSurface *s;
	uintptr_t       base;           /* first pixel of the source rect */
	uint32_t        bpr;
	uint32_t        sx, sy;         /* the source rect's surface position */
	uint32_t        layer;
	uint32_t        ah;             /* the source rect's rows */
	uint32_t        aw, bw, bh;     /* 0446: the source rect's width and the display rect's size */
	bool            gpuWritten;     /* the CPU drops its cache lines of the rows it reads (NegroniGPUSurfaceForCPU) */
	int32_t         px, py;         /* panel position of the display rect (may be off the panel) */
	int32_t         x0, x1, y0, y1; /* its part on the panel */
	uint32_t        stepX, stepY;   /* source pixels per panel pixel, 16.16 */
	bool            scaled;
};

#define NEGRONI_FB_ROW_CPU      0       /* fLyrKind: the CPU composes the row */
#define NEGRONI_FB_ROW_LOWER    1       /* the upper layer is clear in the whole row: a GPU copy of the lower one */
#define NEGRONI_FB_ROW_UPPER    2       /* the upper layer is opaque in the whole row: a GPU copy of it */
#define NEGRONI_FB_COMPOSE_MIN_ROWS     8       /* shorter clear / opaque runs: the CPU (one submission less) */
#define NEGRONI_FB_COMPOSE_SUBMITS      8       /* GPU submissions per composed frame at most; the rest: the CPU */

/*
 * 0398: panel row y of a composed frame through r (one cached row): layer 0 at the bottom, each higher layer
 * premultiplied source-over, nearest scaling, black where no layer is; then written once into d (the 0267 /
 * 0391 clock shift on the band rows). true: the row was shifted.
 */
static bool
negroni_compose_row(uint32_t *r, uint8_t *d, uint32_t W, uint32_t y, const struct NegroniComposeLayer *ly, uint32_t n,
    uint32_t shiftPx, uint32_t top, uint32_t bottom, bool box)
{
	const uint32_t half = W / 2;
	bool any = false;

	for (uint32_t i = 0; i < n; i++) {
		if ((int32_t)y < ly[i].y0 || (int32_t)y >= ly[i].y1) {
			continue;
		}
		uint32_t srow = (uint32_t)(((uint64_t)((int32_t)y - ly[i].py) * ly[i].stepY) >> 16);
		const uint32_t *sp = (const uint32_t *)(ly[i].base + (uintptr_t)srow * ly[i].bpr);
		int32_t x0 = ly[i].x0, x1 = ly[i].x1;
		if (!any) {
			/* the lowest layer on this row: over black, a premultiplied pixel stays as it is */
			if (x0 > 0) {
				bzero(r, (size_t)x0 * 4);
			}
			if (x1 < (int32_t)W) {
				bzero(r + x1, (size_t)(W - (uint32_t)x1) * 4);
			}
			if (!ly[i].scaled) {
				memcpy(r + x0, sp + (x0 - ly[i].px), (size_t)(x1 - x0) * 4);
			} else {
				for (int32_t x = x0; x < x1; x++) {
					r[x] = sp[((uint64_t)(x - ly[i].px) * ly[i].stepX) >> 16];
				}
			}
			any = true;
		} else if (!ly[i].scaled) {
			const uint32_t *q = sp + (x0 - ly[i].px);
			for (int32_t x = x0; x < x1; x++, q++) {
				r[x] = negroni_over(*q, r[x]);
			}
		} else {
			for (int32_t x = x0; x < x1; x++) {
				r[x] = negroni_over(sp[((uint64_t)(x - ly[i].px) * ly[i].stepX) >> 16], r[x]);
			}
		}
	}
	if (!any) {
		bzero(r, (size_t)W * 4);
	}
	const uint8_t *rr = (const uint8_t *)r;
	if (shiftPx > 0 && shiftPx < half && y >= top && y < bottom) {
		if (box) {
			/* 0391: the box n to the right, the n columns right of it into the opened gap */
			negroni_fb_copy(d, rr, (size_t)W * 4);
			negroni_fb_copy(d + (uint64_t)(NEGRONI_FB_CLOCK_BOX_LEFT + shiftPx) * 4, rr + (uint64_t)NEGRONI_FB_CLOCK_BOX_LEFT * 4,
			    (size_t)(NEGRONI_FB_CLOCK_BOX_RIGHT - NEGRONI_FB_CLOCK_BOX_LEFT) * 4);
			negroni_fb_copy(d + (uint64_t)NEGRONI_FB_CLOCK_BOX_LEFT * 4, rr + (uint64_t)NEGRONI_FB_CLOCK_BOX_RIGHT * 4,
			    (size_t)shiftPx * 4);
		} else {
			/* 0267: the left half n to the right, its last n pixels to the left edge */
			negroni_fb_copy(d + (uint64_t)shiftPx * 4, rr, (size_t)(half - shiftPx) * 4);
			negroni_fb_copy(d, rr + (uint64_t)(half - shiftPx) * 4, (size_t)shiftPx * 4);
			negroni_fb_copy(d + (uint64_t)half * 4, rr + (uint64_t)half * 4, (size_t)(W - half) * 4);
		}
		return true;
	}
	negroni_fb_copy(d, rr, (size_t)W * 4);
	return false;
}

/* 0398: NEGRONI_FB_ROW_LOWER if the n pixels at p are all clear (0), _UPPER if all opaque (alpha 255), else _CPU */
static uint8_t
negroni_compose_row_kind(const uint32_t *p, uint32_t n)
{
	uint64_t ors = 0, ands = ~0ull, v[4];
	uint32_t x = 0;

	for (; x + 8 <= n; x += 8) {
		memcpy(v, p + x, sizeof(v));
		ors |= v[0] | v[1] | v[2] | v[3];
		ands &= v[0] & v[1] & v[2] & v[3];
		if (ors != 0 && (ands & 0xff000000ff000000ull) != 0xff000000ff000000ull) {
			return NEGRONI_FB_ROW_CPU;
		}
	}
	for (; x < n; x++) {
		ors |= p[x];
		ands &= p[x] | 0xffffffff00000000ull;
	}
	if (ors == 0) {
		return NEGRONI_FB_ROW_LOWER;
	}
	return (ands & 0xff000000ff000000ull) == 0xff000000ff000000ull ? NEGRONI_FB_ROW_UPPER : NEGRONI_FB_ROW_CPU;
}

/*
 * 0398: the frame's layers composed into the panel buffer: layer 0 at the bottom (CoreAnimation puts a detached
 * layer on 0 under its framebuffer on 1), each higher layer premultiplied source-over, nearest-pixel scaling when
 * the source and display rects differ, black where no layer is. The CPU reads only the surfaces (cached), never
 * the write-combined panel memory, and writes each panel row once (negroni_compose_row). shiftPx: the 0267 clock
 * shift applied to the band rows on the way (0: none). Two unscaled full-panel layers, both GPU copies allowed
 * (held, fence passed, as present()'s copy loop): the row runs where the upper layer is all clear or all opaque
 * are GPU 2D copies of one layer (*gpuFence: the newest), the CPU composes only the mixed rows and the band.
 * Only 32-bit BGRA single-plane surfaces; another layer is left out with one line (composeRefuse). Every panel
 * row is written (0269 counts the frame as full). Work loop.
 */
bool
AppleCLCD::compose(const uint8_t *rec, const uint32_t *fences, NegroniSurface *const *held, uint32_t shiftPx,
    bool *shifted, uint32_t *gpuFence)
{
	struct NegroniComposeLayer ly[NEGRONI_FB_LAYERS];
	uint32_t n = 0, mask = get32(rec, 0x104), used = 0, fence = 0, gpuRows = 0;

	*gpuFence = 0;
	for (uint32_t layer = 0; layer < NEGRONI_FB_LAYERS; layer++) {
		uint32_t id = get32(rec, 0x54 + 4 * layer);
		if (!(mask & (1u << layer)) || id == 0) {
			continue;
		}
		NegroniSurface *s = negroni_surface_copy(id);
		if (s == NULL) {
			continue;               /* gone since the swap */
		}
		const uint8_t *a = rec + 0x64 + 16 * layer, *b = rec + 0xc4 + 16 * layer;
		int32_t sx = (int32_t)get32(a, 0), sy = (int32_t)get32(a, 4), aw = (int32_t)get32(a, 8), ah = (int32_t)get32(a, 12);
		int32_t dx = (int32_t)get32(b, 0), dy = (int32_t)get32(b, 4), bw = (int32_t)get32(b, 8), bh = (int32_t)get32(b, 12);
		uint32_t bpe = s->bytesPerElement ? s->bytesPerElement : 4;
		const char *why = NULL;
		uintptr_t k = 0;
		if (bw <= 0 || bh <= 0) {
			bw = (int32_t)s->width;
			bh = (int32_t)s->height;
		}
		if (aw <= 0 || ah <= 0) {
			aw = bw;
			ah = bh;
		}
		if (sx < 0 || sy < 0) {
			sx = sy = 0;
		}
		if (bpe != 4 || s->elementWidth != 1 || s->elementHeight != 1 || s->planeCount > 1 ||
		    (s->pixelFormat != 0x42475241 /* 'BGRA' */ && s->pixelFormat != 0)) {
			why = "not 32-bit BGRA";
		} else if ((uint64_t)sx + (uint64_t)aw > s->width || (uint64_t)sy + (uint64_t)ah > s->height || bw <= 0 || bh <= 0) {
			why = "source rect outside the surface";
		} else if (s->memory == NULL || (uint64_t)s->offset + (uint64_t)(sy + ah - 1) * s->bytesPerRow +
		    (uint64_t)(sx + aw) * 4 > s->memory->getLength()) {
			why = "source rect outside the memory";
		} else if ((k = s->kernelAddress()) == 0) {
			why = "no kernel mapping";
		}
		if (why != NULL) {
			composeRefuse(layer, s, (layer << 28) ^ s->pixelFormat ^ (uint32_t)(uintptr_t)why, why);
			s->release();
			continue;
		}
		struct NegroniComposeLayer *l = &ly[n];
		l->s = s;
		l->bpr = s->bytesPerRow;
		l->sx = (uint32_t)sx;
		l->sy = (uint32_t)sy;
		l->layer = layer;
		l->base = k + s->offset + (uintptr_t)sy * s->bytesPerRow + (uintptr_t)sx * 4;
		l->px = dx - fOffX;     /* logical (presented) display coordinates -> panel coordinates */
		l->py = dy - fOffY;
		l->x0 = l->px < 0 ? 0 : l->px;
		l->y0 = l->py < 0 ? 0 : l->py;
		l->x1 = l->px + bw > (int32_t)fWidth ? (int32_t)fWidth : l->px + bw;
		l->y1 = l->py + bh > (int32_t)fHeight ? (int32_t)fHeight : l->py + bh;
		l->scaled = aw != bw || ah != bh;
		l->stepX = (uint32_t)(((uint64_t)aw << 16) / (uint64_t)bw);
		l->stepY = (uint32_t)(((uint64_t)ah << 16) / (uint64_t)bh);
		if (l->x0 >= l->x1 || l->y0 >= l->y1) {
			s->release();
			continue;               /* off the panel */
		}
		l->ah = (uint32_t)ah;
		l->aw = (uint32_t)aw;
		l->bw = (uint32_t)bw;
		l->bh = (uint32_t)bh;
		l->gpuWritten = fences[layer] != 0;     /* its swap-time fence passed */
		used |= 1u << layer;
		n++;
	}

	const uint32_t W = fWidth, H = fHeight, half = W / 2, top = negroni_clock_top(), bottom = negroni_clock_bottom();
	const bool box = shiftPx > 0 && negroni_clock_box(W, shiftPx) && W >= NEGRONI_FB_CLOCK_BOX_RIGHT + shiftPx;
	const bool band = shiftPx > 0 && shiftPx < half;
	/* 0446: one scaled full-panel layer (CoreAnimation renders 1125x2436, the panel is
	 * 1440x3200): scale it on the 2D engine (CP_BLIT BLIT_OP_SCALE). The CPU nearest path
	 * below took 47 ms a frame on the one core; the GPU copy takes about 0.2 ms. */
	if (n == 1 && ly[0].scaled && shiftPx == 0 && held != NULL && fences != NULL &&
	    ly[0].px == 0 && ly[0].py == 0 && ly[0].x0 == 0 && ly[0].y0 == 0 &&
	    ly[0].x1 == (int32_t)W && ly[0].y1 == (int32_t)H &&
	    ly[0].bw == W && ly[0].bh == H && ly[0].sx == 0 && ly[0].sy == 0 &&
	    ly[0].aw == (uint32_t)ly[0].s->width && ly[0].ah == (uint32_t)ly[0].s->height &&
	    ly[0].layer < NEGRONI_FB_LAYERS && held[ly[0].layer] == ly[0].s && NegroniGPUPresentReady()) {
		uint32_t written = fences[ly[0].layer];
		bool behind = written != 0 && ly[0].s->gpuFence != written && !NegroniGPUFenceDone(ly[0].s->gpuFence);
		bool behindOk = behind && fGpuBehind && fDbuf && fDbTarget >= 0 && fDbTarget != fDbShown &&
		    fDbTarget != fDbFlipped && negroni_badges <= 0 && negroni_fp_hl_show() == 0;
		if (written != 0 && NegroniGPUFenceDone(written) && (!behind || behindOk)) {
			uint32_t zf = NegroniGPUPresentScaled(ly[0].s, fDrawPhys, fRowBytes, H,
			    ly[0].sx, ly[0].sy, ly[0].aw, ly[0].ah, 0, 0, W, H);
			if (zf != 0) {
				ly[0].s->release();
				*gpuFence = zf;
				fComposedGPU++;
				if (fComposed++ == 0 || fComposed % 1000 == 0) {
					IOLog("NEGRONI FB: 0398 %llu frames composed, %llu with GPU copies (this one: scaled single layer 0x%x of 0x%x, %u of %u rows by the GPU)\n",
					    fComposed, fComposedGPU, used, mask & ((1u << NEGRONI_FB_LAYERS) - 1), H, H);
				}
				return true;
			}
		}
	}
	bool shiftedRows = false, gpu = n == 2 && held != NULL && NegroniGPUPresentReady();

	/* the GPU copies of present()'s loop: held for the GPU, fence passed, behind newer work only into a back buffer */
	for (uint32_t i = 0; gpu && i < n; i++) {
		const struct NegroniComposeLayer *l = &ly[i];
		uint32_t written = fences[l->layer];
		bool behind = written != 0 && l->s->gpuFence != written && !NegroniGPUFenceDone(l->s->gpuFence);
		gpu = !l->scaled && l->x0 == 0 && l->y0 == 0 && l->x1 == (int32_t)W && l->y1 == (int32_t)H &&
		    held[l->layer] == l->s && written != 0 && NegroniGPUFenceDone(written) &&
		    (!behind || (fGpuBehind && fDbuf && fDbTarget >= 0 && fDbTarget != fDbShown && fDbTarget != fDbFlipped &&
		    negroni_badges <= 0 && negroni_fp_hl_show() == 0));
	}
	/* the GPU wrote them: none of the CPU's old lines over what it reads (the lower layer of a GPU frame: per CPU run) */
	for (uint32_t i = 0; i < n; i++) {
		if (ly[i].gpuWritten && !(gpu && i == 0)) {
			NegroniGPUSurfaceForCPU(ly[i].s, (uint64_t)ly[i].s->offset + (uint64_t)ly[i].sy * ly[i].bpr,
			    (uint64_t)ly[i].ah * ly[i].bpr);
		}
	}
	memset(fLyrKind, NEGRONI_FB_ROW_CPU, H);
	if (gpu) {
		/* each row: the upper layer all clear, all opaque, or mixed (the band: the CPU shifts it) */
		for (uint32_t y = 0; y < H; y++) {
			if (!(band && y >= top && y < bottom)) {
				const uint32_t *u = (const uint32_t *)(ly[1].base + (uintptr_t)((int32_t)y - ly[1].py) * ly[1].bpr) - ly[1].px;
				fLyrKind[y] = negroni_compose_row_kind(u, W);
			}
		}
		/* runs; short ones to the CPU */
		for (uint32_t y = 0, y1; y < H; y = y1) {
			for (y1 = y + 1; y1 < H && fLyrKind[y1] == fLyrKind[y]; y1++) {
			}
			if (fLyrKind[y] != NEGRONI_FB_ROW_CPU && y1 - y < NEGRONI_FB_COMPOSE_MIN_ROWS) {
				memset(fLyrKind + y, NEGRONI_FB_ROW_CPU, y1 - y);
			}
		}
		/* one layer's runs per submission (6 rects); a refused or capped submission: those rows to the CPU */
		uint32_t submits = 0;
		for (uint32_t i = 0; i < 2; i++) {
			const struct NegroniComposeLayer *l = &ly[i];
			const uint8_t kind = i == 0 ? NEGRONI_FB_ROW_LOWER : NEGRONI_FB_ROW_UPPER;
			struct NegroniGPURect r[NEGRONI_GPU_PRESENT_RECTS];
			uint32_t nr = 0;
			for (uint32_t y = 0, y1; y <= H; y = y1) {
				y1 = y + 1;
				if (y < H && fLyrKind[y] == kind) {
					for (; y1 < H && fLyrKind[y1] == kind; y1++) {
					}
					r[nr++] = { l->sx + (uint32_t)(-l->px), l->sy + (uint32_t)((int32_t)y - l->py), 0, y, W, y1 - y };
				}
				if (nr == NEGRONI_GPU_PRESENT_RECTS || (y >= H && nr > 0)) {
					uint32_t f = submits < NEGRONI_FB_COMPOSE_SUBMITS ?
					    NegroniGPUPresentRects(l->s, fDrawPhys, fRowBytes, H, r, nr) : 0;
					submits++;
					for (uint32_t j = 0; j < nr; j++) {
						if (f == 0) {
							memset(fLyrKind + r[j].dy, NEGRONI_FB_ROW_CPU, r[j].h);
						} else {
							gpuRows += r[j].h;
						}
					}
					if (f != 0 && (fence == 0 || (int32_t)(f - fence) > 0)) {
						fence = f;
					}
					nr = 0;
				}
			}
		}
		for (uint32_t y = 0, y1; ly[0].gpuWritten && y < H; y = y1) {
			for (y1 = y + 1; y1 < H && fLyrKind[y1] == fLyrKind[y]; y1++) {
			}
			if (fLyrKind[y] == NEGRONI_FB_ROW_CPU) {
				NegroniGPUSurfaceForCPU(ly[0].s, (uint64_t)ly[0].s->offset +
				    (uint64_t)(ly[0].sy + (uint32_t)((int32_t)y - ly[0].py)) * ly[0].bpr, (uint64_t)(y1 - y) * ly[0].bpr);
			}
		}
	}
	for (uint32_t y = 0; y < H; y++) {
		if (fLyrKind[y] == NEGRONI_FB_ROW_CPU) {
			shiftedRows |= negroni_compose_row(fLyrRow, (uint8_t *)(fPixels + (uint64_t)y * fRowBytes), W, y, ly, n,
			    shiftPx, top, bottom, box);
		}
	}
	if (shiftedRows) {
		*shifted = true;
		fClockCopyCPU++;
	}
	*gpuFence = fence;
	fComposedGPU += fence != 0;
	if (fComposed++ == 0 || fComposed % 1000 == 0) {
		IOLog("NEGRONI FB: 0398 %llu frames composed from several layers, %llu with GPU row copies (this one: layers "
		    "0x%x of 0x%x, %u, %u of %u rows by the GPU)\n", fComposed, fComposedGPU, used,
		    mask & ((1u << NEGRONI_FB_LAYERS) - 1), n, gpuRows, H);
	}
	for (uint32_t i = 0; i < n; i++) {
		ly[i].s->release();
	}
	return true;
}

/*
 * held: the frame's surfaces swap() holds for a GPU present (NULL entries: that layer, if any,
 * goes the CPU way). fences: each layer's swap-time GPU fence (0254), done or given up when the
 * tick calls this. Returns the newest GPU copy's fence, 0 if the CPU did everything.
 */
uint32_t
AppleCLCD::present(const uint8_t *rec, NegroniSurface *const *held, const uint32_t *fences)
{

	uint32_t mask = get32(rec, 0x104);
	bool topRedrawn = false;
	uint32_t fence = 0;             /* the newest GPU copy of this frame */
	bool gpuReady = NegroniGPUPresentReady(), cpuCopied = false;
	const int32_t clockRows = (int32_t)negroni_clock_bottom(), clockTop = (int32_t)negroni_clock_top();   /* 0391 */
	/*
	 * 0267: the clock shift inside the copy. A frame of one layer that covers the status bar's
	 * left half is written with that strip already shifted (GPU: four rectangles in one
	 * submission; CPU: three memcpys per strip row): the CPU never reads the write-combined panel
	 * memory (an uncached read, ~10 MB/s: the in-place memmove of 120 x 540 pixels took several
	 * ms with the display engine scanning the half-shifted strip) and nothing changes the strip
	 * after the copy. The n pixels the shift pushes out at the middle of the screen (the notch
	 * area of the 1125-wide canvas: no status bar item there) fill the n pixels it opens at the
	 * left edge (0256 filled them with the edge pixel of each row).
	 */
	const uint32_t shiftPx = fClockCopy ? negroni_clock_shift_px() : 0, half = fWidth / 2;
	const bool oneLayer = __builtin_popcount(mask & ((1u << NEGRONI_FB_LAYERS) - 1)) == 1;
	bool shiftedInCopy = false;


	if (!fConsolePaused) {
		int quiet = 0;
		fConsolePaused = true;
		if (PE_parse_boot_argn("negronifb_noconsole", &quiet, sizeof(quiet)) && quiet != 0) {
			/* Not PE_initialize_console(kPEDisableScreen): its console switch
			 * writes the read-only-late cons_ops_index and panics. */
			negroni_console_muted = 1;
		}
	}
		/*
	 * 0390e: a swap with no surface on any enabled layer (the configure-time
	 * swaps CoreAnimation sends while it sets the display up) has nothing to draw:
	 * skip the whole copy/compose/GPU/badge machinery.  vsyncFired still publishes
	 * fPresentedID after the call, so SwapWait sleepers wake.
	 */
	{
		bool zany = false;
		for (uint32_t layer = 0; layer < NEGRONI_FB_LAYERS; layer++) {
			if ((get32(rec, 0x104) & (1u << layer)) && get32(rec, 0x54 + 4 * layer) != 0) {
				zany = true;
				break;
			}
		}
		if (!zany) {
			return 0;
		}
	}

	/* 0398: several layers: composed row by row (every panel row written, the clock band shifted on the way) */
	uint32_t composedFence = 0;
	const bool composed = composeFrame(rec) &&
	    compose(rec, fences, held, shiftPx < half ? shiftPx : 0, &shiftedInCopy, &composedFence);
	if (composed) {
		topRedrawn = true;
		cpuCopied = true;
		fence = composedFence;  /* the GPU row copies: the surfaces stay held and the buffer flips after it */
	}
	for (uint32_t layer = 0; !composed && layer < NEGRONI_FB_LAYERS; layer++) {
		uint32_t id = get32(rec, 0x54 + 4 * layer);
		const uint8_t *a = rec + 0x64 + 16 * layer;
		const uint8_t *b = rec + 0xc4 + 16 * layer;
		int32_t sx = (int32_t)get32(a, 0), sy = (int32_t)get32(a, 4);
		int32_t dx = (int32_t)get32(b, 0), dy = (int32_t)get32(b, 4);
		int32_t w = (int32_t)get32(b, 8), h = (int32_t)get32(b, 12);

		if (!(mask & (1u << layer)) || id == 0) {
			continue;
		}
		NegroniSurface *s = negroni_surface_copy(id);
		if (negroni_fb_swaps_logged < 16) {
			negroni_fb_swaps_logged++;
			IOLog("NEGRONI FB: swap %u layer %u surface %u %ux%u fmt 0x%x bpr %u a %d,%d %ux%u b %d,%d %dx%d\n",
			    get32(rec, 0x50), layer, id, s ? s->width : 0, s ? s->height : 0,
			    s ? s->pixelFormat : 0, s ? s->bytesPerRow : 0, sx, sy, get32(a, 8),
			    get32(a, 12), dx, dy, w, h);
		}
		if (s == NULL || s == fSurface) {
			OSSafeReleaseNULL(s);
			continue;
		}
		uintptr_t src = s->kernelAddress();
		uint32_t bpe = s->bytesPerElement ? s->bytesPerElement : 4;
		if (w <= 0 || h <= 0) {
			w = (int32_t)s->width;
			h = (int32_t)s->height;
		}
		if (sx < 0 || sy < 0) {
			sx = sy = 0;
		}
		if (dx < 0 || dy < 0) {
			dx = dy = 0;
		}
		/* Logical (presented) display coordinates -> panel coordinates. */
		dx -= fOffX;
		dy -= fOffY;
		if (dx < 0) {
			sx -= dx;
			w += dx;
			dx = 0;
		}
		if (dy < 0) {
			sy -= dy;
			h += dy;
			dy = 0;
		}
		if (w > (int32_t)s->width - sx) {
			w = (int32_t)s->width - sx;
		}
		if (h > (int32_t)s->height - sy) {
			h = (int32_t)s->height - sy;
		}
		if (w > (int32_t)fWidth - dx) {
			w = (int32_t)fWidth - dx;
		}
		if (h > (int32_t)fHeight - dy) {
			h = (int32_t)fHeight - dy;
		}
		uint64_t last = (uint64_t)s->offset + (uint64_t)(sy + h - 1) * s->bytesPerRow +
		    (uint64_t)(sx + w) * 4;
		bool fits = !(w <= 0 || h <= 0 || s->elementWidth != 1 || s->elementHeight != 1 ||
		    s->memory == NULL || last > s->memory->getLength());
		if (!fits) {
			src = 0;
		}
		uint32_t written = fences[layer];      /* 0254: the swap-time fence, not s->gpuFence */
		/* 0254: not done now = given up. Newer work that lists s (s->gpuFence moved on): the ring is
		 * in order, so a 2D copy would wait behind it; the CPU copies now instead. */
		bool stale = written != 0 && !NegroniGPUFenceDone(written);
		bool behind = s->gpuFence != written && !NegroniGPUFenceDone(s->gpuFence);
		bool inCopy = shiftPx > 0 && shiftPx < half && oneLayer && dy == 0 && dx == 0 &&
		    h >= clockRows && w >= (int32_t)half;
		/*
		 * 0389: behind newer GPU work, but into a back buffer of 0269 (not the one shown or being flipped): the 2D copy
		 * waits behind that work on the ring and the flip waits for its fence, so the late copy never tears. Not with
		 * CPU drawing over the frame (badges, the fingerprint highlight): presentFinish would wait for that copy.
		 */
		bool behindOk = behind && fGpuBehind && fDbuf && fDbTarget >= 0 && fDbTarget != fDbShown &&
		    fDbTarget != fDbFlipped && negroni_badges <= 0 && negroni_fp_hl_show() == 0;
		if (fits && bpe == 4 && written != 0 && !stale && (!behind || behindOk) && gpuReady && held[layer] == s) {
			if (dy == 0 && dx == 0 && h >= clockRows && w >= (int32_t)fWidth / 2) {
				topRedrawn = true;
			}
			uint32_t f;
			if (inCopy) {
				/* rows below the strip as they are; the strip's left half n to the right, its
				 * last n pixels to the left edge; the strip's right half as it is */
				struct NegroniGPURect r[NEGRONI_GPU_PRESENT_RECTS];
				uint32_t nr = 0, R = (uint32_t)clockRows, T = (uint32_t)clockTop, B = R - T, n = shiftPx;
				if (T > 0) {
					r[nr++] = { (uint32_t)sx, (uint32_t)sy, 0, 0, (uint32_t)w, T };    /* 0391: rows above the band */
				}
				if ((uint32_t)h > R) {
					r[nr++] = { (uint32_t)sx, (uint32_t)sy + R, 0, R, (uint32_t)w, (uint32_t)h - R };
				}
				if (negroni_clock_box(fWidth, n) && (uint32_t)w >= NEGRONI_FB_CLOCK_BOX_RIGHT + n) {
					/* 0391: the band's left part, the box n to the right, the fill from right of the box, the rest */
					const uint32_t a = NEGRONI_FB_CLOCK_BOX_LEFT, bb = NEGRONI_FB_CLOCK_BOX_RIGHT;
					r[nr++] = { (uint32_t)sx, (uint32_t)sy + T, 0, T, a, B };
					r[nr++] = { (uint32_t)sx + a, (uint32_t)sy + T, a + n, T, bb - a, B };
					r[nr++] = { (uint32_t)sx + bb, (uint32_t)sy + T, a, T, n, B };
					r[nr++] = { (uint32_t)sx + bb + n, (uint32_t)sy + T, bb + n, T, (uint32_t)w - bb - n, B };
				} else {
					r[nr++] = { (uint32_t)sx, (uint32_t)sy + T, n, T, half - n, B };
					r[nr++] = { (uint32_t)sx + half - n, (uint32_t)sy + T, 0, T, n, B };
					if ((uint32_t)w > half) {
						r[nr++] = { (uint32_t)sx + half, (uint32_t)sy + T, half, T, (uint32_t)w - half, B };
					}
				}
				f = NegroniGPUPresentRects(s, fDrawPhys, fRowBytes, fHeight, r, nr);
				if (f != 0) {
					shiftedInCopy = true;
					fClockCopyFrames++;
				}
			} else {
				f = NegroniGPUPresent(s, fDrawPhys, fRowBytes, fHeight, (uint32_t)sx, (uint32_t)sy,
				    (uint32_t)dx, (uint32_t)dy, (uint32_t)w, (uint32_t)h);
			}
			if (f != 0) {
				fence = f;
				if (behind) {
					fStatBehind++;          /* 0389 */
					if (fBehindFrames++ < 4) {
						IOLog("NEGRONI FB: 0389 frame %u: GPU copy of surface %u behind newer GPU work (fence %u, "
						    "surface now at %u) into panel buffer %d, no CPU copy\n", get32(rec, 0x50), s->id, written,
						    s->gpuFence, fDbTarget);
					}
				}
				s->release();
				continue;
			}
		}
		if (src != 0 && bpe == 4 && fence != 0) {
			/* this layer lies over a GPU copy of the same frame: after it */
			NegroniGPUFenceWait(fence, NEGRONI_FB_GPU_COPY_WAIT_MS);
		}
		if (src != 0 && bpe == 4 && written != 0) {
			/* the GPU wrote it: its swap-time fence passed (the tick checked it, no wait here), and
			 * none of the CPU's old lines over it */
			NegroniGPUSurfaceForCPU(s, (uint64_t)s->offset + (uint64_t)sy * s->bytesPerRow,
			    (uint64_t)h * s->bytesPerRow);
		}
		if (src != 0 && bpe == 4) {
			cpuCopied = true;
			if (dy == 0 && dx == 0 && h >= clockRows && w >= (int32_t)fWidth / 2) {
				topRedrawn = true;      /* this frame rewrote the status bar's left ear */
			}
			for (int32_t y = 0; y < h; y++) {
				uint8_t *d = (uint8_t *)(fPixels + (uint64_t)(dy + y) * fRowBytes + (uint64_t)dx * 4);
				const uint8_t *r = (const uint8_t *)(src + s->offset + (uint64_t)(sy + y) * s->bytesPerRow +
				    (uint64_t)sx * 4);
				if (inCopy && y >= clockTop && y < clockRows && negroni_clock_box(fWidth, shiftPx) &&
				    w >= (int32_t)(NEGRONI_FB_CLOCK_BOX_RIGHT + shiftPx)) {
					/* 0391: the box n to the right, the n columns right of it into the opened gap */
					negroni_fb_copy(d, r, (size_t)w * 4);
					negroni_fb_copy(d + (uint64_t)(NEGRONI_FB_CLOCK_BOX_LEFT + shiftPx) * 4, r + (uint64_t)NEGRONI_FB_CLOCK_BOX_LEFT * 4,
					    (size_t)(NEGRONI_FB_CLOCK_BOX_RIGHT - NEGRONI_FB_CLOCK_BOX_LEFT) * 4);
					negroni_fb_copy(d + (uint64_t)NEGRONI_FB_CLOCK_BOX_LEFT * 4, r + (uint64_t)NEGRONI_FB_CLOCK_BOX_RIGHT * 4,
					    (size_t)shiftPx * 4);
				} else if (inCopy && y >= clockTop && y < clockRows) {
					/* 0267: the strip row shifted while it is copied (dx == 0, w >= half) */
					negroni_fb_copy(d + (uint64_t)shiftPx * 4, r, (size_t)(half - shiftPx) * 4);
					negroni_fb_copy(d, r + (uint64_t)(half - shiftPx) * 4, (size_t)shiftPx * 4);
					negroni_fb_copy(d + (uint64_t)half * 4, r + (uint64_t)half * 4, (size_t)(w - (int32_t)half) * 4);
				} else {
					negroni_fb_copy(d, r, (size_t)w * 4);
				}
			}
			if (inCopy) {
				shiftedInCopy = true;
				fClockCopyCPU++;
			}
		}
		s->release();
	}
	if (fence != 0) {
		fLastGPUFence = fence;
		fGPUFrames++;
	} else if (cpuCopied) {
		fCPUFrames++;
	}
	/* 0441: a real frame has just landed on the panel: stop drawing console text on the panel.
	 * Later printf/IOLog lines grid-drew over static CoreAnimation frames (text bled through
	 * the UI) and 3x glyph drawing into the write-combined panel costs CPU. _cnputs() still
	 * appends every line to the boot log ring; panics draw again (panic_active).
	 * negronifb_console_gui=0 keeps the old console-over-GUI behavior. */
	if ((fence != 0 || cpuCopied) && !negroni_console_muted) {
		int keep = 0;
		if (!PE_parse_boot_argn("negronifb_console_gui", &keep, sizeof(keep)) || keep != 0) {
			negroni_console_muted = 1;
		}
	}
	if ((fGPUFrames + fCPUFrames) % 1000 == 999) {
		IOLog("NEGRONI FB: %llu frames by the GPU, %llu by the CPU\n", fGPUFrames, fCPUFrames);
	}
	/*
	 * 0267: the CPU's drawing over the copy (the 0256 shift when the copy did not shift, the
	 * badges) is presentFinish(); with negronifb_notifylate it runs after the vsync notification
	 * for a GPU copy (its fence wait no longer delays the swap id CoreAnimation waits for).
	 */
	bool cpuShift = topRedrawn && negroni_clock_shift_px() > 0 && !shiftedInCopy;
	if (topRedrawn && !cpuShift) {
		fShiftPending = false;          /* the copy rewrote the strip (shifted, or no shift) */
	}
	if (shiftedInCopy && fClockCopyLogged < 4) {
		fClockCopyLogged++;
		IOLog("NEGRONI FB: clock shift inside the copy (%s), %llu GPU + %llu CPU frames so far\n",
		    fence != 0 ? "GPU, 4 rectangles" : "CPU", fClockCopyFrames, fClockCopyCPU);
	}
	fFinishTop = cpuShift;
	fFinishFence = fence;
	negroni_fp_present_tick();      /* 0354: a frame on the panel memory path */
	fFinishPending = cpuShift || negroni_badges != 0 || negroni_fp_hl_show() > 0;   /* 0351/0354: only while shown */
	if (fFinishPending && (!fNotifyLate || fence == 0 || fZCActive)) {
		presentFinish();
	}
	return fence;
}

/*
 * 0267: what present() leaves to draw with the CPU over the frame: the 0256 clock shift (after
 * the GPU copy's fence; pending for shiftTick when it is not done in NEGRONI_FB_GPU_COPY_WAIT_MS)
 * and the badges. Work loop.
 */
void
AppleCLCD::presentFinish(void)
{
	uint32_t fence = fFinishFence;
	bool topRedrawn = fFinishTop;

	fFinishPending = false;
	bool copied = true;             /* the GPU's copy of this frame is in the panel memory */
	if (fence != 0 && (topRedrawn || negroni_badges > 0 || negroni_fp_hl_show() > 0)) {
		/* the CPU draws over the GPU's picture: after it */
		copied = NegroniGPUFenceWait(fence, NEGRONI_FB_GPU_COPY_WAIT_MS);
	}
	if (topRedrawn) {
		if (fence != 0 && !copied) {
			/* 0256: not yet in the panel memory: the shift waits for the fence (shiftTick); a
			 * shift now would move the previous frame's rows again, under the engine's write */
			fShiftFence = fence;
			fShiftPending = true;
			fShiftDeferred++;
		} else {
			fShiftPending = false;
			negroni_shift_clock(fPixels, fRowBytes, fWidth, fHeight);
		}
	}
	negroni_draw_badge(fPixels, fRowBytes, fWidth, fHeight);
	negroni_fp_draw_highlight(fPixels, fRowBytes, fWidth, fHeight);   /* 0351/0354 */
}

/*
 * 0256: the clock shift of a frame whose GPU copy was not done when present() ran. Work loop,
 * every vsync tick: as soon as the fence is done the strip is shifted, once. A newer frame that
 * rewrote the top (present() with topRedrawn) replaces or clears it before this runs.
 */
void
AppleCLCD::shiftTick(void)
{
	if (!fShiftPending) {
		return;
	}
	if (!NegroniGPUFenceDone(fShiftFence)) {
		return;
	}
	fShiftPending = false;
	fShiftLate++;
	negroni_shift_clock(fPixels, fRowBytes, fWidth, fHeight);
	if (fShiftLogged < 8) {
		fShiftLogged++;
		IOLog("NEGRONI FB: clock shift after fence %u (deferred %llu, done late %llu)\n", fShiftFence,
		    fShiftDeferred, fShiftLate);
	}
}

/* ---- zero-copy scanout (0234) ---- */

/*
 * Read what ABL left in the display engine (read only) and check it is the layout the flips
 * assume: one pipe, or two side by side, fetching the panel memory from row 0 with its stride.
 * Then, with negronifb_zerocopy=1, the rest of the splash region becomes display slots.
 */
void
AppleCLCD::zeroCopyInit(void)
{
	int on = 0, probe = 1, quiet = 0, badge = 0;
	uint32_t ctl = ~0u, width = 0;
	const char *why = NULL;

	PE_parse_boot_argn("negronifb_zerocopy", &on, sizeof(on));
	PE_parse_boot_argn("negronifb_dpuprobe", &probe, sizeof(probe));
	PE_parse_boot_argn("negronifb_noconsole", &quiet, sizeof(quiet));
	PE_parse_boot_argn("negronibadge", &badge, sizeof(badge));
	PE_parse_boot_argn("negronifb_ctl", &ctl, sizeof(ctl));
	if (!probe && !on) {
		return;
	}
	if (fPhys != NEGRONI_SPLASH_PA) {
		IOLog("NEGRONI FB: zero-copy: the panel memory 0x%llx is not the splash region\n", fPhys);
		return;
	}
	fMdss = ml_io_map_unmappable(NEGRONI_MDSS_PA, NEGRONI_MDSS_LEN, NEGRONI_WIMG_IO);
	if (fMdss == 0) {
		IOLog("NEGRONI FB: zero-copy: no mapping of the display engine\n");
		return;
	}
	for (uint32_t p = 0; p < NEGRONI_SSPPS; p++) {
		vm_offset_t b = fMdss + negroni_sspp_off[p];
		uint32_t addr = negroni_dpu_rd(b + SSPP_SRC0_ADDR);
		IOLog("NEGRONI FB: DPU %s addr 0x%x size 0x%x xy 0x%x out 0x%x at 0x%x stride 0x%x format 0x%x op 0x%x\n",
		    negroni_sspp_name[p], addr, negroni_dpu_rd(b + SSPP_SRC_SIZE), negroni_dpu_rd(b + SSPP_SRC_XY),
		    negroni_dpu_rd(b + SSPP_OUT_SIZE), negroni_dpu_rd(b + SSPP_OUT_XY), negroni_dpu_rd(b + SSPP_SRC_YSTRIDE0),
		    negroni_dpu_rd(b + SSPP_SRC_FORMAT), negroni_dpu_rd(b + SSPP_SRC_OP_MODE));
		if (addr == (uint32_t)fPhys && fZCPipes < 2) {
			fZCPipe[fZCPipes++] = p;
		} else if (addr == (uint32_t)fPhys) {
			why = "more than two pipes fetch the panel memory";
		}
	}
	for (uint32_t c = 0; c < NEGRONI_CTLS; c++) {
		vm_offset_t b = fMdss + negroni_ctl_off[c];
		uint32_t intf = negroni_dpu_rd(b + CTL_INTF_ACTIVE);
		IOLog("NEGRONI FB: DPU CTL%u layer 0x%x 0x%x 0x%x 0x%x top 0x%x flush 0x%x intf 0x%x fetch 0x%x\n", c,
		    negroni_dpu_rd(b + CTL_LAYER0), negroni_dpu_rd(b + CTL_LAYER0 + 4), negroni_dpu_rd(b + CTL_LAYER0 + 8),
		    negroni_dpu_rd(b + CTL_LAYER0 + 12), negroni_dpu_rd(b + CTL_TOP), negroni_dpu_rd(b + CTL_FLUSH), intf,
		    negroni_dpu_rd(b + CTL_FETCH_PIPE_ACTIVE));
		if (ctl == ~0u && (intf & CTL_INTF_DSI0)) {
			ctl = c;
		}
	}
	if (ctl >= NEGRONI_CTLS) {
		ctl = 0;
	}
	fZCCtl = negroni_ctl_off[ctl];
	for (uint32_t i = 0; i < fZCPipes; i++) {
		vm_offset_t b = fMdss + negroni_sspp_off[fZCPipe[i]];
		uint32_t size = negroni_dpu_rd(b + SSPP_SRC_SIZE);
		fZCAblAddr[i] = negroni_dpu_rd(b + SSPP_SRC0_ADDR);
		fZCAblXY[i] = negroni_dpu_rd(b + SSPP_SRC_XY);
		fZCAblStride[i] = negroni_dpu_rd(b + SSPP_SRC_YSTRIDE0);
		if ((size >> 16) != fHeight || (fZCAblXY[i] >> 16) != 0 || (fZCAblXY[i] & 0xffff) != width ||
		    (fZCAblStride[i] & 0xffff) != fRowBytes) {
			why = "the pipes' layout differs (size, crop or stride)";
		}
		width += size & 0xffff;
		fZCFlush |= 1u << negroni_sspp_flush[fZCPipe[i]];
	}
	fZCFlush |= CTL_FLUSH_CTL;
	fZCLayoutOk = why == NULL && fZCPipes != 0 && width == fWidth;     /* 0269 needs only this part */
	uint64_t base = fPhys + round_page((uint64_t)fRowBytes * fHeight);
	uint64_t slotSize = trunc_page((NEGRONI_DB_END - base) / NEGRONI_ZC_SLOTS);    /* 0269: not into the 0268 DSI buffer */
	if (why != NULL) {
	} else if (fZCPipes == 0) {
		why = "no pipe fetches the panel memory";
	} else if (width != fWidth) {
		why = "the pipes do not cover the panel's width";
	} else if (fOffX < 0 || fOffY < 0 || (uint32_t)fOffX + fWidth > fLogicalW || (uint32_t)fOffY + fHeight > fLogicalH) {
		why = "the canvas does not cover the panel (negronifb_shift)";
	} else if (slotSize < round_page((uint64_t)fLogicalW * 4 * fLogicalH)) {
		why = "no room for display slots in the splash region";
	} else if (!on) {
		why = "off (boot-arg negronifb_zerocopy=1 turns it on)";
	} else if (!quiet) {
		why = "off: the console draws over the GUI (negronifb_noconsole=0)";
	} else if (badge) {
		why = "off: negronibadge=1 draws into the panel memory";
	}
	IOLog("NEGRONI FB: zero-copy %s: %u pipe(s) %s%s%s at CTL%u, flush bits 0x%x, %u slots of %llu bytes at 0x%llx, crop %d,%d\n",
	    why != NULL ? why : "ready", fZCPipes, fZCPipes ? negroni_sspp_name[fZCPipe[0]] : "-", fZCPipes > 1 ? "+" : "",
	    fZCPipes > 1 ? negroni_sspp_name[fZCPipe[1]] : "", ctl, fZCFlush, NEGRONI_ZC_SLOTS, slotSize, base, fOffX, fOffY);
	if (why == NULL) {
		fZCReady = true;
		negroni_fb_zc = this;
		negroni_surface_set_display_slots(base, slotSize, NEGRONI_ZC_SLOTS, fLogicalW, fLogicalH, NEGRONI_FB_FORMAT_BGRA);
	}
}

/* The display slot surface a swap shows alone in layer 0, full canvas (retained), or NULL. */
NegroniSurface *
AppleCLCD::zeroCopySurface(const uint8_t *rec)
{
	const uint8_t *a = rec + 0x64, *b = rec + 0xc4;

	if (!fZCReady || (get32(rec, 0x104) & 0xf) != 1 || get32(a, 0) != 0 || get32(a, 4) != 0 ||
	    get32(b, 0) != 0 || get32(b, 4) != 0 || get32(a, 8) != fLogicalW || get32(a, 12) != fLogicalH ||
	    get32(b, 8) != fLogicalW || get32(b, 12) != fLogicalH) {
		return NULL;
	}
	NegroniSurface *s = negroni_surface_copy(get32(rec, 0x54));
	if (s != NULL && (s->slot < 0 || s->width != fLogicalW || s->height != fLogicalH || s->phys == 0 ||
	    s->bytesPerRow > 0xffff || (s->bytesPerRow & 63) != 0 || s->phys + s->allocSize > NEGRONI_DB_END)) {
		OSSafeReleaseNULL(s);
	}
	return s;
}

/* The engine took the last flush (it clears the bits at the frame start that applies them). */
bool
AppleCLCD::zeroCopyLatched(void)
{
	return fMdss == 0 || (negroni_dpu_rd(fMdss + fZCCtl + CTL_FLUSH) & fZCFlush) == 0;
}

/*
 * A taken flush: the frame shown before goes back to CoreAnimation. tick (work loop): count the
 * vsyncs a flush waits; too many and zero-copy is off for good.
 */
void
AppleCLCD::zeroCopyRetire(bool tick)
{
	NegroniSurface *old = NULL;
	bool stuck = false;

	if (fMdss == 0) {
		return;
	}
	IOLockLock(fLock);
	if (fZCNextValid && zeroCopyLatched()) {
		old = fZCShown;
		fZCShown = fZCNext;
		fZCNext = NULL;
		fZCNextValid = false;
		if (fZCNextID > fPresentedID) {
			fPresentedID = fZCNextID;
			IOLockWakeup(fLock, &fPresentedID, true);           /* oc: swapWait sleepers */
		}
	} else if (fZCNextValid && tick && ++fZCNextTicks > NEGRONI_ZC_LATCH_TICKS) {
		stuck = true;
	}
	IOLockUnlock(fLock);
	if (old != NULL) {
		zeroCopyUnshow(old);
	}
	if (stuck) {
		IOLog("NEGRONI FB: zero-copy off: the display engine does not take flushes (CTL_FLUSH 0x%x)\n",
		    negroni_dpu_rd(fMdss + fZCCtl + CTL_FLUSH));
		fZCReady = false;
		zeroCopyStop(true);
	}
}

/* No longer shown: the clock shift undone, the hold and the reference given back. */
void
AppleCLCD::zeroCopyUnshow(NegroniSurface *s)
{
	if (s->saved && s->save != NULL) {
		uintptr_t k = s->kernelAddress();
		uint32_t half = fWidth / 2, bpr = s->bytesPerRow;
		if (k != 0) {
			uintptr_t top = k + (uint64_t)fOffY * bpr;
			for (uint32_t y = negroni_clock_top(); y < negroni_clock_bottom(); y++) {
				memcpy((uint32_t *)(top + (uint64_t)y * bpr) + fOffX, (uint32_t *)s->save + (uint64_t)y * half,
				    (size_t)half * 4);
			}
			negroni_surface_cache(top, (uint64_t)negroni_clock_bottom() * bpr, kNegroniCacheFlush);
		}
		s->saved = false;
	}
	negroni_surface_hold(s, false);
	s->release();
}

/*
 * negronifb_clockshift on a frame the engine shows itself: the left ear of the status bar
 * shifted in the framebuffer (as negroni_shift_clock does in the panel memory), its pixels kept
 * to put back when CoreAnimation gets the framebuffer again (zeroCopyUnshow).
 */
void
AppleCLCD::zeroCopyShiftClock(NegroniSurface *s, uintptr_t k, bool gpu)
{
	uint32_t half = fWidth / 2, bpr = s->bytesPerRow, rows = negroni_clock_bottom(), size = rows * half * 4;
	uint32_t band = negroni_clock_top();    /* 0391 */

	if (negroni_clock_shift < 0) {
		negroni_clock_shift = 0;
		PE_parse_boot_argn("negronifb_clockshift", &negroni_clock_shift, sizeof(negroni_clock_shift));
		if (negroni_clock_shift < 0 || negroni_clock_shift > 400) {
			negroni_clock_shift = 0;
		}
	}
	uint32_t n = (uint32_t)negroni_clock_shift;
	if (n == 0 || n >= half || s->saved || (uint64_t)fOffY + rows > s->height ||
	    (uint64_t)fOffX + half > s->width) {
		return;
	}
	if (s->save == NULL) {
		s->save = IOMallocData(size);
		s->saveSize = s->save != NULL ? size : 0;
		if (s->save == NULL) {
			return;
		}
	}
	uintptr_t top = k + (uint64_t)fOffY * bpr;
	if (gpu) {
		/* the GPU's pixels from memory, not lines the CPU caches may still hold from before */
		negroni_surface_cache(top, (uint64_t)rows * bpr, kNegroniCacheFlush);
	}
	for (uint32_t y = band; y < rows; y++) {
		uint32_t *row = (uint32_t *)(top + (uint64_t)y * bpr) + fOffX;
		const uint32_t *saved = (const uint32_t *)s->save + (uint64_t)y * half;
		memcpy((uint32_t *)s->save + (uint64_t)y * half, row, (size_t)half * 4);
		/* 0267/0391: the same shift and fill as the copy paths (2 x half: the box test sees the row width) */
		negroni_clock_row_inplace(row, 2 * half, n, fClockCopy ? saved : NULL);
	}
	negroni_surface_cache(top, (uint64_t)rows * bpr, kNegroniCacheClean);
	s->saved = true;
}

/* ABL's values back in the pipes: they fetch the panel memory from the next frame on. No lock (panic). */
void
AppleCLCD::zeroCopyRestore(void)
{
	if (fMdss == 0 || fZCPipes == 0) {
		return;
	}
	for (uint32_t i = 0; i < fZCPipes; i++) {
		vm_offset_t b = fMdss + negroni_sspp_off[fZCPipe[i]];
		negroni_dpu_wr(b + SSPP_SRC_YSTRIDE0, fZCAblStride[i]);
		negroni_dpu_wr(b + SSPP_SRC_XY, fZCAblXY[i]);
		negroni_dpu_wr(b + SSPP_SRC0_ADDR, fZCAblAddr[i]);
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	negroni_dpu_wr(fMdss + fZCCtl + CTL_FLUSH, fZCFlush);
}

/*
 * The pipes back on the panel memory (it must hold the frame to show). now: everything held is
 * given back at once (display off, a stuck engine); else when the engine takes the flush. Work loop.
 */
void
AppleCLCD::zeroCopyStop(bool now)
{
	NegroniSurface *shown = NULL, *next = NULL;
	bool active = fZCActive;

	if (now) {
		dbufPark();     /* 0269: display off (0275 black, 0258 sleep): drawn into the shown buffer */
	}
	if (!active && fZCShown == NULL && fZCNext == NULL && !fZCNextValid) {
		return;
	}
	for (uint32_t i = 0; i < 80 && fZCNextValid && !zeroCopyLatched(); i++) {
		delay_for_interval(500, kMicrosecondScale);
	}
	zeroCopyRetire(false);
	if (active) {
		zeroCopyRestore();
	}
	IOLockLock(fLock);
	fZCActive = false;
	if (now || fZCNextValid) {
		shown = fZCShown;
		next = fZCNext;
		fZCShown = fZCNext = NULL;
		fZCNextValid = false;
		fPresentedID = fEndedID;
		IOLockWakeup(fLock, &fPresentedID, true);               /* oc: swapWait sleepers */
	} else if (active) {
		fZCNextValid = true;            /* back to the panel memory: the shown one goes when it is taken */
		fZCNextID = fPresentedID;
		fZCNextTicks = 0;
	}
	IOLockUnlock(fLock);
	if (shown != NULL) {
		zeroCopyUnshow(shown);
	}
	if (next != NULL) {
		zeroCopyUnshow(next);
	}
	static uint32_t logged;
	if (active && logged < 32) {
		logged++;
		IOLog("NEGRONI FB: zero-copy paused: the pipes fetch the panel memory again\n");
	}
}

/* Show slot surface s (retained and held: taken over) from the next frame on. Work loop. */
void
AppleCLCD::flip(NegroniSurface *s, uint32_t id)
{
	static uint32_t logged;
	uintptr_t k = s->kernelAddress();
	uint32_t y0 = 0, y1 = 0, bpr = s->bytesPerRow;
	bool gpu = s->gpuFence != 0;

	if (!fConsolePaused) {
		fConsolePaused = true;
		negroni_console_muted = 1;      /* zero-copy needs negronifb_noconsole=1 */
	}
	if (k == 0) {
		negroni_surface_hold(s, false);
		s->release();
		return;
	}
	if (negroni_surface_take_dirty(s, &y0, &y1) && !gpu) {
		/* the rows CoreAnimation's CPU renderer wrote, out of the CPU caches for the engine */
		y0 = y0 > (uint32_t)fOffY ? y0 : (uint32_t)fOffY;
		y1 = y1 < (uint32_t)fOffY + fHeight ? y1 : (uint32_t)fOffY + fHeight;
		if (y0 < y1) {
			negroni_surface_cache(k + (uint64_t)y0 * bpr, (uint64_t)(y1 - y0) * bpr, kNegroniCacheClean);
		}
	}
	zeroCopyShiftClock(s, k, gpu);
	for (uint32_t i = 0; i < fZCPipes; i++) {
		vm_offset_t b = fMdss + negroni_sspp_off[fZCPipe[i]];
		uint32_t x = (fZCAblXY[i] & 0xffff) + (uint32_t)fOffX, y = (fZCAblXY[i] >> 16) + (uint32_t)fOffY;
		negroni_dpu_wr(b + SSPP_SRC_YSTRIDE0, (fZCAblStride[i] & 0xffff0000u) | bpr);
		negroni_dpu_wr(b + SSPP_SRC_XY, y << 16 | x);
		negroni_dpu_wr(b + SSPP_SRC0_ADDR, (uint32_t)s->phys);
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	negroni_dpu_wr(fMdss + fZCCtl + CTL_FLUSH, fZCFlush);
	IOLockLock(fLock);
	fZCActive = true;
	fZCNext = s;
	fZCNextValid = true;
	fZCNextID = id;
	fZCNextTicks = 0;
	IOLockUnlock(fLock);
	fZCFrames++;
	if (logged < 4) {
		/* bring-up: how long the engine takes to apply a flip (expected: up to one 8.3 ms frame) */
		uint64_t t0 = mach_absolute_time(), ns;
		uint32_t i;
		logged++;
		for (i = 0; i < 80 && !zeroCopyLatched(); i++) {
			delay_for_interval(250, kMicrosecondScale);
		}
		absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
		IOLog("NEGRONI FB: flip %u: slot %d at 0x%llx (%s, rows %u-%u cleaned), %s after %llu us\n", id, s->slot,
		    s->phys, gpu ? "GPU" : "CPU", y0, y1, zeroCopyLatched() ? "taken" : "NOT taken", ns / 1000);
	} else if (fZCFrames % 1000 == 0) {
		IOLog("NEGRONI FB: %llu frames shown zero-copy\n", fZCFrames);
	}
}

/* ---- panel double buffering (0269) ---- */

/*
 * negronifb_dbuf=1: present() writes a buffer the display engine does not fetch, and the pipes
 * get that buffer's address once the copy is done, the way Android's commit does it
 * (sde_hw_sspp_setup_sourceaddress sde_hw_sspp.c:925-948: SSPP_SRC0_ADDR; sde_hw_ctl_trigger_flush_v1
 * sde_hw_ctl.c:685-711: CTL_FLUSH with the pipe's bit, sspp_tbl :78-79, and CTL bit 17; the engine
 * takes the flushed registers at the next frame start). The UEFI's auto-refresh is the frame
 * start here (no CTL_START: under auto-refresh Android does not kick either,
 * sde_encoder_phys_cmd.c:2169-2175): a flip written before a TE is shown from that TE on, a whole
 * frame, never half a copy. The buffers: the panel memory (ABL's, at the pipes' address) and
 * negronifb_dbufn - 1 more (default 2: three in all) right after it in the splash region. Two
 * buffers would let the GPU path reach 60 frames/s only: the copy into the back buffer ends some
 * ms after the tick, the flip goes at the next tick, and the buffer that was shown is free only
 * after that flip is taken, one tick later again. Pipes, CTL and flush bits come from 0234's probe
 * (zeroCopyInit, read only). negronifb_dbuf=0 (default): one buffer, as before.
 */
void
AppleCLCD::dbufInit(void)
{
	uint32_t on = 0, n = NEGRONI_DB_MAX;
	const char *why = NULL;
	uint64_t size = round_page((uint64_t)fRowBytes * fHeight);

	fDrawPhys = fPhys;
	fDbShown = 0;
	fDbFlipped = fDbTarget = -1;
	fDbDraw = 0;
	fDb[0].phys = fPhys;
	fDb[0].pixels = fPixels;
	fDb[0].surface = fSurface;
	fDb[0].state = kNegroniDbShown;
	PE_parse_boot_argn("negronifb_dbuf", &on, sizeof(on));
	PE_parse_boot_argn("negronifb_dbufn", &n, sizeof(n));
	if (!on) {
		IOLog("NEGRONI FB: 0269 double buffering off (negronifb_dbuf=0): one panel buffer\n");
		return;
	}
	n = n < 2 ? 2 : (n > NEGRONI_DB_MAX ? NEGRONI_DB_MAX : n);
	if (fMdss == 0 || !fZCLayoutOk) {
		why = "the DPU probe found no pipe layout to flip (negronifb_dpuprobe=0, or see the NEGRONI FB: DPU lines)";
	} else if (fZCReady) {
		why = "zero-copy (negronifb_zerocopy=1) has the splash region";
	} else if (fPhys + n * size > NEGRONI_DB_END) {
		why = "no room in the splash region";
	}
	for (uint32_t i = 1; why == NULL && i < n; i++) {
		fDb[i].phys = fPhys + i * size;
		fDb[i].surface = negroni_surface_create_physical(fDb[i].phys, fWidth, fHeight, fRowBytes, NEGRONI_FB_FORMAT_BGRA);
		fDb[i].pixels = fDb[i].surface != NULL ? fDb[i].surface->kernelAddress() : 0;
		fDb[i].state = kNegroniDbFree;
		if (fDb[i].pixels == 0) {
			why = "a buffer cannot be mapped";
		}
	}
	if (why != NULL) {
		IOLog("NEGRONI FB: 0269 double buffering off: %s\n", why);
		return;
	}
	fDbN = n;
	fDbuf = true;
	negroni_fb_zc = this;           /* the panic hook puts the pipes back on the panel memory */
	IOLog("NEGRONI FB: 0269 double buffering on: %u panel buffers of 0x%llx at 0x%llx 0x%llx%s0x%llx, pipe(s) %s%s%s, "
	    "CTL at +0x%x, flush bits 0x%x\n", n, size, fDb[0].phys, fDb[1].phys, n > 2 ? " " : "", n > 2 ? fDb[2].phys : 0ULL,
	    negroni_sspp_name[fZCPipe[0]], fZCPipes > 1 ? "+" : "", fZCPipes > 1 ? negroni_sspp_name[fZCPipe[1]] : "",
	    fZCCtl, fZCFlush);
}

bool
AppleCLCD::dbufAnyPending(void)
{
	for (uint32_t i = 0; i < fDbN; i++) {
		if (fDb[i].state == kNegroniDbPending) {
			return true;
		}
	}
	return false;
}

/*
 * Which buffer this frame (rec) is written into; false: none yet, the frame stays pending (next
 * tick). A frame of one layer that covers the whole panel goes into a free buffer; anything else
 * (several layers, a part of the panel) is drawn over the picture on screen, so it waits until
 * no copy and no flip is outstanding and then goes into the shown buffer (the old single-buffer
 * way, rare: CoreAnimation sends full-canvas frames of one layer). A frame with the panel memory
 * itself as a layer (GetLayerDefaultSurface) shows the panel memory. Work loop, fLock held.
 */
bool
AppleCLCD::dbufTarget(const uint8_t *rec)
{
	uint32_t mask = get32(rec, 0x104), layers = 0;
	int32_t last = -1;
	bool panel = false, full = false;

	fDbTarget = -1;
	for (uint32_t layer = 0; layer < NEGRONI_FB_LAYERS; layer++) {
		uint32_t id = get32(rec, 0x54 + 4 * layer);
		if (!(mask & (1u << layer)) || id == 0) {
			continue;
		}
		layers++;
		last = (int32_t)layer;
		panel = panel || (fSurface != NULL && id == fSurface->id);
	}
	if (!panel && layers == 1) {
		/* present()'s mapping: logical -> panel coordinates, clipped at the left/top edge */
		const uint8_t *a = rec + 0x64 + 16 * last, *b = rec + 0xc4 + 16 * last;
		int32_t aw = (int32_t)get32(a, 8), ah = (int32_t)get32(a, 12);
		int32_t dx = (int32_t)get32(b, 0) - fOffX, dy = (int32_t)get32(b, 4) - fOffY;
		int32_t w = (int32_t)get32(b, 8), h = (int32_t)get32(b, 12);
		int32_t cx = dx < 0 ? -dx : 0, cy = dy < 0 ? -dy : 0;
		full = (int32_t)get32(b, 0) >= 0 && (int32_t)get32(b, 4) >= 0 && w > 0 && h > 0 && dx <= 0 && dy <= 0 &&
		    w - cx >= (int32_t)fWidth && h - cy >= (int32_t)fHeight &&
		    aw - cx >= (int32_t)fWidth && ah - cy >= (int32_t)fHeight;
	} else if (!panel && layers > 1 && composeFrame(rec)) {
		full = true;            /* 0398: the composition writes every panel row */
	}
	int32_t t = -1;
	if (panel) {
		t = fDbFlipped < 0 && !dbufAnyPending() ? 0 : -1;
	} else if (full) {
		for (uint32_t i = 0; i < fDbN && t < 0; i++) {
			if (fDb[i].state == kNegroniDbFree) {
				t = (int32_t)i;
			}
		}
	} else if (fDbFlipped < 0 && !dbufAnyPending()) {
		t = fDbShown;
		fStatDbInPlace++;
	}
	if (t >= 0 && fShiftPending && t != fDbDraw) {
		t = -1;                 /* 0256: the last frame's clock shift is still to do in its buffer */
	}
	if (t < 0) {
		fStatDbWaits++;
		return false;
	}
	fDbTarget = t;
	fDbDraw = t;
	fPixels = fDb[t].pixels;
	fDrawPhys = fDb[t].phys;
	return true;
}

/* present() queued the frame into fDbTarget (fence: its newest GPU copy, 0: all done by the CPU). */
void
AppleCLCD::dbufQueued(uint32_t fence)
{
	int32_t t = fDbTarget;

	fDbTarget = -1;
	if (!fDbuf || t < 0 || t == fDbShown || t == fDbFlipped) {
		return;                 /* drawn in place */
	}
	fDb[t].state = kNegroniDbPending;
	fDb[t].fence = fence;
	fDb[t].seq = ++fDbSeq;
}

/* The pipes fetch buffer i from the next frame start on. */
void
AppleCLCD::dbufFlip(int32_t i)
{
	/* the CPU's stores to the write-combined buffer (copy, badges) reach memory before the engine reads it */
	__asm__ volatile ("dsb sy" ::: "memory");
	for (uint32_t p = 0; p < fZCPipes; p++) {
		negroni_dpu_wr(fMdss + negroni_sspp_off[fZCPipe[p]] + SSPP_SRC0_ADDR, (uint32_t)fDb[i].phys);
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	negroni_dpu_wr(fMdss + fZCCtl + CTL_FLUSH, fZCFlush);
	fDb[i].state = kNegroniDbFlipped;
	fDbFlipped = i;
	fDbFlipTicks = 0;
	fDbFlipAt = mach_absolute_time();
	fStatDbFlips++;
	fDbFlipsTotal++;
	if (fDbLogged < 4) {
		/* bring-up: how long the engine takes to apply a flip (expected: up to one 8.3 ms frame) */
		uint32_t k;
		uint64_t ns;
		fDbLogged++;
		for (k = 0; k < 80 && !zeroCopyLatched(); k++) {
			delay_for_interval(250, kMicrosecondScale);
		}
		absolutetime_to_nanoseconds(mach_absolute_time() - fDbFlipAt, &ns);
		IOLog("NEGRONI FB: 0269 flip %llu: buffer %d at 0x%llx (fence %u), %s after %llu us, CTL_FLUSH 0x%x\n",
		    fDbFlipsTotal, i, fDb[i].phys, fDb[i].fence, zeroCopyLatched() ? "taken" : "NOT taken", ns / 1000,
		    negroni_dpu_rd(fMdss + fZCCtl + CTL_FLUSH));
	}
}

/*
 * Every vsync tick (tick) and after the frame's copy (not tick): a taken flip makes its buffer the
 * shown one and frees the one before; the newest pending buffer whose copy is done (and whose
 * CPU drawing, presentFinish / the 0256 shift, is done) is flipped. Work loop.
 */
void
AppleCLCD::dbufTick(bool tick)
{
	if (!fDbuf) {
		return;
	}
	if (fDbFlipped >= 0) {
		if (zeroCopyLatched()) {
			uint64_t dt = mach_absolute_time() - fDbFlipAt;
			if (dt > fStatDbLatchMaxAbs) {
				fStatDbLatchMaxAbs = dt;
			}
			if (fDbShown >= 0 && fDbShown != fDbFlipped) {
				fDb[fDbShown].state = kNegroniDbFree;
			}
			fDbShown = fDbFlipped;
			fDb[fDbShown].state = kNegroniDbShown;
			fDbFlipped = -1;
		} else if (tick && !fPowerOff && !fArPaused && ++fDbFlipTicks > NEGRONI_DB_LATCH_TICKS) {
			dbufOff("the display engine does not take flips");
			return;
		}
	}
	/* pending buffers older than the one on screen: free once the GPU is done with them */
	for (uint32_t i = 0; i < fDbN; i++) {
		if (fDb[i].state == kNegroniDbPending && fDb[i].seq < fDb[fDbShown].seq &&
		    (fDb[i].fence == 0 || fenceGone(fDb[i].fence))) {
			fDb[i].state = kNegroniDbFree;
		}
	}
	if (fDbFlipped >= 0) {
		return;                 /* one flip at a time: the buffer it replaces is still fetched */
	}
	int32_t best = -1;
	for (uint32_t i = 0; i < fDbN; i++) {
		if (fDb[i].state == kNegroniDbPending && fDb[i].seq > fDb[fDbShown].seq &&
		    (best < 0 || fDb[i].seq > fDb[best].seq)) {
			best = (int32_t)i;
		}
	}
	if (best < 0 || (fDb[best].fence != 0 && !fenceGone(fDb[best].fence))) {
		return;
	}
	if (best == fDbDraw && (fFinishPending || fShiftPending)) {
		return;                 /* the CPU still draws into it (presentFinish, shiftTick) */
	}
	dbufFlip(best);
}

/*
 * Display off (zeroCopyStop(true), 0275 tick 0): the black and the dark panel go into the buffer
 * on screen; no flip. The GPU copies into the other buffers are done (0275 waited for the last
 * one), so they become free. Work loop.
 */
void
AppleCLCD::dbufPark(void)
{
	if (!fDbuf) {
		return;
	}
	for (uint32_t i = 0; i < 80 && fDbFlipped >= 0 && !zeroCopyLatched(); i++) {
		delay_for_interval(250, kMicrosecondScale);
	}
	if (fDbFlipped >= 0) {
		if (!zeroCopyLatched()) {
			dbufOff("a flip was not taken before the display went off");
			return;
		}
		if (fDbShown != fDbFlipped) {
			fDb[fDbShown].state = kNegroniDbFree;
		}
		fDbShown = fDbFlipped;  /* taken: no new flip here, the black goes into this one */
		fDb[fDbShown].state = kNegroniDbShown;
		fDbFlipped = -1;
	}
	for (uint32_t i = 0; i < fDbN; i++) {
		if ((int32_t)i != fDbShown) {
			fDb[i].state = kNegroniDbFree;
		}
	}
	fDbDraw = fDbShown;
	fPixels = fDb[fDbShown].pixels;
	fDrawPhys = fDb[fDbShown].phys;
}

/* Back to one buffer for good: the pipes on the panel memory (ABL's values). Work loop. */
void
AppleCLCD::dbufOff(const char *why)
{
	IOLog("NEGRONI FB: 0269 double buffering off: %s (CTL_FLUSH 0x%x, %llu flips)\n", why,
	    negroni_dpu_rd(fMdss + fZCCtl + CTL_FLUSH), fDbFlipsTotal);
	NegroniGPUFenceWait(fLastGPUFence, NEGRONI_FB_GPU_COPY_WAIT_MS);
	fDbuf = false;
	zeroCopyRestore();
	for (uint32_t i = 0; i < fDbN; i++) {
		fDb[i].state = i == 0 ? kNegroniDbShown : kNegroniDbFree;
	}
	fDbShown = fDbDraw = 0;
	fDbFlipped = fDbTarget = -1;
	fPixels = fDb[0].pixels;
	fDrawPhys = fPhys;
	IOLockLock(fLock);
	fDirty = true;                  /* the latest frame again, into the panel memory */
	IOLockUnlock(fLock);
}

/*
 * SwapWait: 0 when swap id is on screen, else kIOReturnBusy at once (0254; before: a wait of at
 * most NEGRONI_ZC_WAIT_MS in zero-copy mode only). CoreAnimation passes the swap that showed its
 * other framebuffer before it draws into this one again (ios-s9 0096), so this keeps it out of
 * the framebuffer the engine is fetching or the tick has not copied yet.
 */
IOReturn
AppleCLCD::swapWait(uint32_t id)
{
	uint64_t t0 = mach_absolute_time();
	bool done;

	/*
	 * 0254: one check, no wait, in every mode (QuartzCore 20H392 IOMFBDisplay::can_update_
	 * 0x1882be944, swap_wait_timeout 0x18853c088: CA retries with usleep(100) for up to 1 ms or
	 * tries again at its next heartbeat; a 0 return gives the surface back to CA's renderer).
	 * On screen: the record with this id or a later one was copied into the panel memory or
	 * flipped and taken by the engine.
	 */
	zeroCopyRetire(false);
	IOLockLock(fLock);
	done = id == 0 || fPowerOff || id > fEndedID || fPresentedID >= id;
	if (!done && fSwapWaitMs != 0) {
		/* oc: sleep until the tick shows this frame (IOLockWakeup on fPresentedID)
		 * or fSwapWaitMs pass.  iOS 26's QuartzCore keeps swapping while SwapWait
		 * answers busy at once (boot 222: ~1300 swaps/s for 10 presents/s). */
		uint64_t wait_ticks = 0, deadline;
		nanoseconds_to_absolutetime((uint64_t)fSwapWaitMs * 1000000ull, &wait_ticks);
		deadline = t0 + wait_ticks;
		while (!(id == 0 || fPowerOff || id > fEndedID || fPresentedID >= id)) {
			if (IOLockSleepDeadline(fLock, &fPresentedID, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) {
				break;
			}
		}
		done = id == 0 || fPowerOff || id > fEndedID || fPresentedID >= id;
	}
	IOLockUnlock(fLock);
	if (fStats) {
		uint64_t dt = mach_absolute_time() - t0;
		__atomic_fetch_add(&fStatWaits, 1, __ATOMIC_RELAXED);
		__atomic_fetch_add(&fStatWaitAbs, dt, __ATOMIC_RELAXED);
		if (!done) {
			__atomic_fetch_add(&fStatWaitTimeouts, 1, __ATOMIC_RELAXED);
		}
		uint64_t max = __atomic_load_n(&fStatWaitMaxAbs, __ATOMIC_RELAXED);
		while (dt > max && !__atomic_compare_exchange_n(&fStatWaitMaxAbs, &max, dt, true,
		    __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
		}
	}
	return done ? kIOReturnSuccess : kIOReturnBusy;
}

/* Panic (NegroniPlatformExpert.cpp kPEPanicBegin): the panic text is drawn into the panel memory. */
extern "C" void
negroni_fb_panic(void)
{
	AppleCLCD *fb = negroni_fb_zc;

	if (fb != NULL && (fb->fZCReady || fb->fDbuf)) {
		fb->zeroCopyRestore();  /* 0269: the panic text goes to the panel memory, ABL's buffer */
	}
	negroni_backlight_panic();      /* 0258: a sleeping or dark panel shows the panic text */
}

/*
 * 0268: INTF_1 of the DSI display for the backlight's panel wake (NegroniBacklight.cpp
 * wakePanel): pause the auto-refresh during the on-command, re-arm it after, and sample the
 * TE and frame counters. Registers: sde_hw_intf.c:80-95 (INTF_TEAR_AUTOREFRESH_CONFIG 0x2B4,
 * bit 31 enable, [15:0] frames per refresh; sde_hw_intf_setup_autorefresh_config :668-686),
 * INTF_FRAME_COUNT 0xAC, the tear interrupt block +0x800 (sde_hw_interrupts.c:24-26).
 */
extern "C" bool negroni_fb_autorefresh_pause(uint32_t *saved);
extern "C" void negroni_fb_autorefresh_resume(uint32_t saved);
extern "C" bool negroni_fb_te_check(uint32_t *te, uint32_t *frames, uint32_t *tear, bool *rearmed);

static vm_offset_t
negroni_fb_intf(void)
{
	AppleCLCD *fb = negroni_fb_main;

	if (fb == NULL) {
		return 0;
	}
	return fb->fIntf != 0 ? fb->fIntf : fb->fMdss != 0 ? fb->fMdss + NEGRONI_INTF1_OFF : fb->fIntfWake;
}

extern "C" bool
negroni_fb_autorefresh_pause(uint32_t *saved)
{
	vm_offset_t intf = negroni_fb_intf();

	if (intf == 0) {
		return false;
	}
	uint32_t ar = negroni_dpu_rd(intf + INTF_TEAR_AUTOREFRESH_CONFIG);
	*saved = ar;
	if (!(ar & (1u << 31))) {
		return false;
	}
	negroni_dpu_wr(intf + INTF_TEAR_AUTOREFRESH_CONFIG, ar & ~(1u << 31));
	__asm__ volatile ("dsb sy" ::: "memory");
	negroni_fb_main->fArPaused = true;     /* 0269: no flip is taken meanwhile */
	return true;
}

extern "C" void
negroni_fb_autorefresh_resume(uint32_t saved)
{
	vm_offset_t intf = negroni_fb_intf();

	if (intf == 0 || !(saved & (1u << 31))) {
		return;
	}
	negroni_fb_main->fArPaused = false;
	if (negroni_dpu_rd(intf + INTF_TEAR_AUTOREFRESH_CONFIG) & (1u << 31)) {
		return;         /* 0259's VRR wake wrote it meanwhile */
	}
	negroni_dpu_wr(intf + INTF_TEAR_AUTOREFRESH_CONFIG, saved);
	__asm__ volatile ("dsb sy" ::: "memory");
}

/*
 * 50 ms of TE pulses (INT_COUNT_VAL frame field), INTF frames and the latched tear interrupt
 * bits. TE pulses but no frame sign (no INTF frame, no AUTOREFRESH_DONE/WR_PTR bit): the
 * auto-refresh is switched off and on once (re-arm) and measured again. Thread context.
 */
extern "C" bool
negroni_fb_te_check(uint32_t *te, uint32_t *frames, uint32_t *tear, bool *rearmed)
{
	vm_offset_t intf = negroni_fb_intf();

	*rearmed = false;
	if (intf == 0) {
		return false;
	}
	for (uint32_t pass = 0; pass < 2; pass++) {
		negroni_dpu_wr(intf + INTF_TEAR_INTR_CLEAR, 0x1f);
		uint32_t c0 = negroni_dpu_rd(intf + INTF_TEAR_INT_COUNT_VAL) >> 16, f0 = negroni_dpu_rd(intf + INTF_FRAME_COUNT);
		IOSleep(50);
		uint32_t c1 = negroni_dpu_rd(intf + INTF_TEAR_INT_COUNT_VAL) >> 16, f1 = negroni_dpu_rd(intf + INTF_FRAME_COUNT);
		*te = (c1 - c0) & 0xffffu;
		*frames = f1 - f0;
		*tear = negroni_dpu_rd(intf + INTF_TEAR_INTR_STATUS) & 0x1fu;
		bool sent = *frames != 0 || (*tear & 0x3u) != 0;
		uint32_t ar = negroni_dpu_rd(intf + INTF_TEAR_AUTOREFRESH_CONFIG);
		if (pass == 1 || *te == 0 || sent || !(ar & (1u << 31))) {
			break;
		}
		negroni_dpu_wr(intf + INTF_TEAR_AUTOREFRESH_CONFIG, ar & ~(1u << 31));
		__asm__ volatile ("dsb sy" ::: "memory");
		IODelay(100);
		negroni_dpu_wr(intf + INTF_TEAR_AUTOREFRESH_CONFIG, ar);
		__asm__ volatile ("dsb sy" ::: "memory");
		*rearmed = true;
	}
	return true;
}

IOReturn
AppleCLCD::newUserClient(task_t owningTask, void *securityID, UInt32 type,
    IOUserClient **handler)
{
    IOMobileFramebufferUserClient *client;

	__atomic_add_fetch(&negroni_open_nuc, 1, __ATOMIC_RELAXED);
	negroni_log_append("zeus nuc enter\n", 15);
    IOLog("NEGRONI FB OPEN: nuc enter type %u this %p id %llu\n", type, this,
        (unsigned long long)getRegistryEntryID());
    client = new IOMobileFramebufferUserClient;
	if (client == NULL) {
		__atomic_add_fetch(&negroni_open_newfail, 1, __ATOMIC_RELAXED);
		negroni_log_append("zeus nuc newfail\n", 17);
		return kIOReturnNoMemory;
	}
    if (!client->initWithTask(owningTask, securityID, type)) {
        client->release();
        IOLog("NEGRONI FB OPEN: nuc init no\n");
        return kIOReturnBadArgument;
    }
    if (!client->attach(this)) {
        client->release();
        IOLog("NEGRONI FB OPEN: nuc attach no\n");
        return kIOReturnUnsupported;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        IOLog("NEGRONI FB OPEN: nuc start no\n");
        return kIOReturnUnsupported;
    }
    *handler = client;
    IOLog("NEGRONI FB OPEN: nuc ok %p\n", client);
    return kIOReturnSuccess;
}

bool
IOMobileFramebufferUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type)
{
	bool oc_ok = IOUserClient::initWithTask(owningTask, securityID, type);
	__atomic_add_fetch(&negroni_open_try, 1, __ATOMIC_RELAXED);
	if (!oc_ok) {
		__atomic_add_fetch(&negroni_open_init_fail, 1, __ATOMIC_RELAXED);
	}
	IOLog("NEGRONI FB OPEN: initWithTask %d type %u\n", (int)oc_ok, type);
	if (!oc_ok) {
		return false;
	}
	fTask = owningTask;
	return true;
}

bool
IOMobileFramebufferUserClient::start(IOService *provider)
{
	fFB = OSDynamicCast(AppleCLCD, provider);
	bool oc_start = (fFB != NULL) ? IOUserClient::start(provider) : false;
	IOLog("NEGRONI FB OPEN: start fb %d ios %d\n", fFB != NULL, (int)oc_start);
	if (fFB == NULL || !oc_start) {
		__atomic_add_fetch(&negroni_open_start_fail, 1, __ATOMIC_RELAXED);
		return false;
	}
	__atomic_add_fetch(&negroni_open_ok, 1, __ATOMIC_RELAXED);
	fFB->addClient(this);
	return true;
}

IOReturn
IOMobileFramebufferUserClient::clientClose(void)
{
	if (fFB != NULL) {
		fFB->removeClient(this);
		IOLockLock(fFB->fLock);
		mach_port_t old = fPort;
		fPort = MACH_PORT_NULL;
		IOLockUnlock(fFB->fLock);
		if (old != MACH_PORT_NULL) {
			releaseNotificationPort(old);
		}
	}
	terminate();
	return kIOReturnSuccess;
}

IOReturn
IOMobileFramebufferUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
    IOMemoryDescriptor **memory)
{
	{
		/* 0390n: what memory does the modern IOMobileFramebuffer userland map?  The data
		 * queue (Shq) for FrameInfo arrives this way: log every request first. */
		char zm[96];
		int zml = snprintf(zm, sizeof(zm), "zeus memForType %u opts %x\n",
			(unsigned)type, options ? (unsigned)*options : 0);
		if (zml > 0) {
			negroni_log_append(zm, zml);
		}
	}
	/* 0390u: the FrameInfo shared data queue, created on the first memory request. */
	if (fFrameInfoQueue == NULL) {
		fFrameInfoQueue = IOSharedDataQueue::withCapacity(64 * 1024);
		if (fFrameInfoQueue != NULL && fPort != MACH_PORT_NULL) {
			fFrameInfoQueue->setNotificationPort(fPort);
		}
	}
	if (fFrameInfoQueue != NULL) {
		*memory = fFrameInfoQueue->getMemoryDescriptor();
		return kIOReturnSuccess;
	}
	return kIOReturnUnsupported;
}

IOReturn
IOMobileFramebufferUserClient::registerNotificationPort(mach_port_t port, __unused UInt32 type,
    __unused io_user_reference_t refCon)
{
	{
		char znp[160];
		int znn = snprintf(znp, sizeof(znp), "zeus rnp port=%x type=%u ref=%llx",
			(unsigned)(uintptr_t)port, (unsigned)type, (unsigned long long)refCon);
		if (znn > 0) {
			negroni_log_append(znp, znn);
		}
	}
	IOLockLock(fFB->fLock);
	fPort = port;
	if (type < NEGRONI_FB_NOTIFY_TYPES) {
		/* 0390m: accept the registration and remember it.  notify() answers these
		 * with the IODataQueue data-available bare header (0390l). */
		fRefcon[type] = refCon;
		fPortType = type;
		if (type == 3) {
			/* 0405 disabled: the queue wiring wakes the IOShqDispatchQueue reader but
			 * the FrameInfo callback is NULL (no FDR data, [fb+0xbb0]=NULL, no DCP),
			 * so the reader crashes with far=0x0 (boots 428-432).
			 */
	}
	}
		fFB->fNotifPort = port;          /* 0400: global: survives client churn */
	IOLockUnlock(fFB->fLock);
	return kIOReturnSuccess;
}

/* 0390d: the pending async method's completion: the reference is the caller's own. */
void
IOMobileFramebufferUserClient::completeAsync(const uint64_t *values, uint32_t count)
{
	io_user_reference_t zv[6];
	uint32_t zn = count < 6 ? count : 6;

	if (!fAsyncPending) {
		return;
	}
	fAsyncPending = false;
	for (uint32_t i = 0; i < zn; i++) {
		zv[i] = values[i];
	}
	{
		static uint32_t zdone;
		if (zdone < 8) {
			char zc[80];
			int zl = snprintf(zc, sizeof(zc), "zeus async done #%u (ref %x)\n", zdone,
				(unsigned)(uintptr_t)fAsyncRef[0]);
			if (zl > 0) {
				negroni_log_append(zc, zl);
			}
		}
		zdone++;
	}
	sendAsyncResult64WithOptions(fAsyncRef, kIOReturnSuccess, zv, zn, kIOUserNotifyOptionCanDrop);
}

/* Called with the framebuffer lock held. */
void
IOMobileFramebufferUserClient::notify(uint32_t type, const uint64_t *values, uint32_t count)
{
	OSAsyncReference64 ref;
	io_user_reference_t zcb = 0;
	uint32_t zt = type;

	{ /* 0400: prefer the FB-global registration (survives the client churn). */
		io_user_reference_t zg = fFB->fNotifFunc[type < 8 ? type : 0];
		if (zg != 0) {
			fFunc[type] = zg;
			fRefcon[type] = fFB->fNotifRefcon[type < 8 ? type : 0];
		}
	}
	if (type == 3) {
		return;         /* 0412: legacy FrameInfo async message: crashed backboardd (boot 454) */
	}
	if (type < NEGRONI_FB_NOTIFY_TYPES && fFunc[type] != 0) {
		zcb = fFunc[type];
		/* the old sel-72 registration gave a real callback */
	} else {
		/* 0390w: the async message is DISABLED — the IOSharedDataQueue (0390u/0390v)
		 * is the only notification channel now.  The async message's reference[1]=0
		 * (callback) causes a PAC crash in backboardd's handler (boots 387/388/391). */
		return;
	}
	if (fPort == MACH_PORT_NULL && fFB->fNotifPort != MACH_PORT_NULL) {
		fPort = fFB->fNotifPort;               /* 0400: the global port */
	}
	if (fPort == MACH_PORT_NULL) {
		static bool zsn;
		if (!zsn) {
			zsn = true;
			char znb[128];
			int znl = snprintf(znb, sizeof(znb), "zeus notify type=%u func=%llx port=%x (no fire)\n",
			    type, (unsigned long long)(uintptr_t)fFunc[type], (unsigned)(uintptr_t)fPort);
			if (znl > 0) {
				negroni_log_append(znb, znl);
			}
		}
		return;
	}
	bzero(ref, sizeof(ref));
	setAsyncReference64(ref, fPort, (mach_vm_address_t)zcb, fRefcon[zt], fTask);
		/* 0390p: FrameInfo async message with the DECODED contract: exactly 2 args
	 * ('cmp w3,#1; b.hi' at IOMFB 0x228c39434 drops numArgs < 2, 'expected %u' = 2).
	 * arg0 low byte = a type, arg1 = the value.  Only ever sent from the late
	 * (post-present) loop: notifylate=1 (the default), never mid-init. */
	{
		/* 0402: the iOS-16 contract: 3 u64 args {count, host_ts, interval}
		* (IOMFBServer::vsync_callback uses host_ts + interval).  The 2-arg
		* form crashed backboardd (boot 428: far=0x1).  The values array carries
		* the 32-bit halves: 0,1=count, 2,3=ts, 4,5=interval. */
		io_user_reference_t zargs[3];
		zargs[0] = (count >= 2) ? (values[0] | (values[1] << 32)) : (io_user_reference_t)fFB->fPresentedID;
		zargs[1] = (count >= 4) ? (values[2] | (values[3] << 32)) : (io_user_reference_t)mach_absolute_time();
		zargs[2] = (count >= 6) ? (values[4] | (values[5] << 32)) : (io_user_reference_t)fFB->fRefreshTicks;
		sendAsyncResult64WithOptions(ref, kIOReturnSuccess, zargs, 3, kIOUserNotifyOptionCanDrop);
	}
	{
		static uint32_t zsent;
		if (zsent < 5 || (zsent % 600) == 0) {
			char zsb[96];
			int zsl = snprintf(zsb, sizeof(zsb), "zeus nfy sent #%u type %u (of %u)\n", zsent, zt, type);
			if (zsl > 0) {
				negroni_log_append(zsb, zsl);
			}
		}
		zsent++;
	}
}

static uint64_t negroni_fb_logged;        /* selectors already logged (< 64) */

static bool
negroni_fb_probe_sel(uint32_t selector)
{
	static uint64_t probed[2];
	if (selector >= 128) {
		return false;
	}
	uint32_t zw = selector / 64;
	uint32_t zb = selector % 64;
	if (probed[zw] & (1ULL << zb)) {
		return false;
	}
	probed[zw] |= 1ULL << zb;
	return true;
}

IOReturn
IOMobileFramebufferUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    __unused IOExternalMethodDispatch *dispatch, __unused OSObject *target,
    __unused void *reference)
{
	IOReturn ret = kIOReturnSuccess;
	uint64_t out[2] = { 0, 0 };
	uint32_t outCount = 0;
	uint8_t block[12];              /* 0364: GetBlock answer, copied after the output is cleared */
	uint32_t blockLen = 0;
	const char *zkey74 = NULL;      /* 0409: sel 74 SupportedFrameInfo key name */

	__atomic_add_fetch(&negroni_fb_sel_total, 1, __ATOMIC_RELAXED);
	if (selector < 64) {
		__atomic_add_fetch(&negroni_fb_sel_calls[selector], 1, __ATOMIC_RELAXED);
	}

	/*
	 * 0390d: the modern userland (iOS 26's backboardd) issues ASYNC method calls
	 * (IOConnectCallAsyncMethod): the wake port and its reference arrive here in
	 * asyncReference, and the caller then WAITS for the completion message on that
	 * port.  Selector 68 was answered synchronously but never completed: backboardd
	 * waited on the port for the rest of the boot (900 s, boot 366, black screen).
	 * Remember the reference; the vsync tick completes it with the vsync values.
	 */
	if (args->asyncReference != NULL && args->asyncReferenceCount > 0) {
		bzero(fAsyncRef, sizeof(fAsyncRef));
		uint32_t zn = args->asyncReferenceCount;
		if (zn > kOSAsyncRef64Count) {
			zn = kOSAsyncRef64Count;
		}
		memcpy(fAsyncRef, args->asyncReference, zn * sizeof(fAsyncRef[0]));
		fAsyncRefCount = zn;
		fAsyncPending = true;
		{
			char za[96];
			int zl = snprintf(za, sizeof(za), "zeus async sel %u ref %llx %llx (wake %x)\n",
				selector, (unsigned long long)fAsyncRef[1], (unsigned long long)fAsyncRef[2],
				(unsigned)(uintptr_t)fAsyncRef[0]);
			if (zl > 0) {
				negroni_log_append(za, zl);
			}
		}
		return kIOReturnSuccess;
	}

	switch (selector) {
	case 23: {              /* SetDigitalOutMode(colour, timing) from QuartzCore */
		uint64_t zc = args->scalarInputCount > 0 ? args->scalarInput[0] : 0;
		uint64_t zt = args->scalarInputCount > 1 ? args->scalarInput[1] : 0;
		char zm[160];
		int zn = snprintf(zm, sizeof(zm), "zeus sel23 colour=%llu timing=%llu in=%u\n",
		    (unsigned long long)zc, (unsigned long long)zt, args->scalarInputCount);
		if (zn > 0) {
			negroni_log_append(zm, zn);
		}
		break;
	}
	case kNegroniFBGetBlock:
		/* 0364: block 0x40 = the current mode: colour id at +4, timing id at +8; every other block reads zeros */
		if (args->scalarInputCount >= 1) {
			static uint64_t seen[4];        /* block ids < 256 already logged */
			uint64_t id = args->scalarInput[0];
			uint64_t off = args->scalarInputCount >= 2 ? args->scalarInput[1] : 0;
			if (id == 0x40 && off == 0 && negroni_fb_modes_on && args->structureOutputDescriptor == NULL &&
			    args->structureOutput != NULL && args->structureOutputSize >= sizeof(block)) {
				uint32_t ids[2] = { NEGRONI_FB_COLOR_ID, NEGRONI_FB_TIMING_ID };
				bzero(block, sizeof(block));
				memcpy(block + 4, ids, sizeof(ids));
				blockLen = sizeof(block);
			}
			if (id < 256 && !(seen[id / 64] & (1ULL << (id % 64)))) {
				seen[id / 64] |= 1ULL << (id % 64);
				char name[32];
				proc_selfname(name, sizeof(name));
				IOLog("NEGRONI FB: %s GetBlock 0x%llx (in %u scalars, out %u bytes): %s\n", name, id,
				    args->scalarInputCount, args->structureOutputSize,
				    blockLen ? "current mode (colour 1, timing 1)" : "zeros");
				char gb[160];
				int gn = snprintf(gb, sizeof(gb), "zeus gb %s id=0x%llx off=%llx scal=%u sout=%u desc=%d modes=%d len=%u\n",
				    name, (unsigned long long)id, (unsigned long long)off, args->scalarInputCount,
				    args->structureOutputSize, args->structureOutputDescriptor != NULL ? 1 : 0,
				    negroni_fb_modes_on ? 1 : 0, blockLen);
				if (gn > 0) {
					negroni_log_append(gb, gn);
				}
			}
		}
		break;
	case kNegroniFBGetLayerDefaultSurface:
		out[0] = negroni_surface_make_send_right(fTask, fFB->fSurface);
		outCount = 1;
		IOLog("NEGRONI GLS: surfaceID=%u\n", (unsigned)out[0]);
		break;
	case kNegroniFBSwapBegin:
		IOLockLock(fFB->fLock);
		out[0] = ++fFB->fSwapID;
		IOLockUnlock(fFB->fLock);
		outCount = 1;
		break;
	case kNegroniFBSwapEnd: {
		uint8_t rec[NEGRONI_FB_SWAP_REC_SIZE];
		if (args->structureInputDescriptor != NULL ||
		    args->structureInputSize < NEGRONI_FB_SWAP_REC_SIZE) {
			ret = kIOReturnBadArgument;
			break;
		}
		{
			const uint8_t *src = (const uint8_t *)args->structureInput;
			/* OC34: iOS 26's IOMobileFramebuffer sends 0x588 bytes from the
			 * display object's +0x18 (it was 0x46c from +0x60): the old
			 * record is there, preceded by 0x48 new bytes. */
			if (args->structureInputSize >= 0x588) {
				src += 0x48;
			}
			memcpy(rec, src, sizeof(rec));
		}
		{
			static int zseN;
			int zse = __atomic_fetch_add(&zseN, 1, __ATOMIC_RELAXED);
			if (zse < 4) {
				const uint8_t *zr = (const uint8_t *)args->structureInput;
				char zb[384];
				int zn = snprintf(zb, sizeof(zb), "zeus swend[%d] size=%llu tok=%u small:",
				    zse, (unsigned long long)args->structureInputSize, (unsigned)fFB->fSwapID);
				for (unsigned int zo = 0; zo + 4 <= args->structureInputSize && zn < (int)sizeof(zb) - 16; zo += 4) {
					uint32_t zv;
					memcpy(&zv, zr + zo, 4);
					if (zv != 0) {
						zn += snprintf(zb + zn, sizeof(zb) - zn, " %x=%x", zo, zv);
					}
				}
				negroni_log_append(zb, zn);
			}
		}
		fFB->layersOwner(this, false);  /* 0398 */
		fFB->swap(rec);
		break;
	}
	case kNegroniFBGetID:
		out[0] = 1;
		outCount = 1;
		break;
	case kNegroniFBGetDisplaySize:
		out[0] = fFB->fLogicalW;
		out[1] = fFB->fLogicalH;
		outCount = 2;
		break;
	case kNegroniFBIsMainDisplay:
		out[0] = 1;
		outCount = 1;
		break;
	case kNegroniFBGetDotPitch:
		out[0] = NEGRONI_FB_DOT_PITCH;
		outCount = 1;
		break;
	case kNegroniFBNotifications:
		if (args->scalarInputCount >= 3 && args->scalarInput[2] < NEGRONI_FB_NOTIFY_TYPES) {
			uint32_t type = (uint32_t)args->scalarInput[2];
			IOLockLock(fFB->fLock);
			fFunc[type] = args->scalarInput[0];
			fRefcon[type] = args->scalarInput[1];
			fFB->fNotifFunc[type] = args->scalarInput[0];   /* 0400: global too */
			fFB->fNotifRefcon[type] = args->scalarInput[1];
			IOLockUnlock(fFB->fLock);
			char name[32];
			proc_selfname(name, sizeof(name));
			IOLog("NEGRONI FB: %s notifications type %u %s\n", name, type,
			    args->scalarInput[0] ? "on" : "off");
		}
		break;
	case kNegroniFBRequestPowerChange:
		if (args->scalarInputCount >= 1) {
			bool off = args->scalarInput[0] == 0;
			IOLog("NEGRONI FB: RequestPowerChange %u\n", (unsigned)args->scalarInput[0]);
			/*
			 * 0258: backboardd's request is the only path to the panel. Off:
			 * the next tick writes black (0275), the one after has the backlight set
			 * DBV 0 and puts the panel to sleep (negronifb_sleep). On: the
			 * backlight wakes the panel at once and the next tick redraws.
			 */
			/* 0382: on, from the slow off tick: tick at once (read before the lock: at worst one extra tick) */
			bool none = false, kick = !off && fFB->fPowerOff && fFB->fFadeStep >= 2;
			IOLockLock(fFB->fLock);
			if (off != fFB->fPowerOff) {
				fFB->fPowerOff = off;
				negroni_gpu_display(!off);      /* 0384: GPU lowest level and slumber while off; does not block */
				fFB->fFadeStep = 0;
				fFB->fVrrOffWait = 0;
				fFB->fDirty = true;     /* on: redraw the latest frame */
				fFB->fLastSwapAbs = mach_absolute_time();
				fFB->vrrWakeLocked();   /* 0259: the panel sleeps and wakes in its full-rate state */
				if (off) {
					fFB->fOffAt = mach_absolute_time();
				} else {
					none = !negroni_backlight_display_on();   /* does not block */
				}
			}
			IOLockUnlock(fFB->fLock);
			if (!off) {
				__atomic_store_n(&negroni_display_asleep, 0, __ATOMIC_RELEASE);        /* 0382 */
			}
			if (kick) {
				fFB->wakeKick();        /* 0382: the next tick now, not at the end of a long off tick */
			}
			if (none) {
				IOLog("NEGRONI FB: display on (sleep-out 0 ms, no backlight service)\n");
			}
		}
		break;
	case kNegroniFBSwapWait:
		if (args->scalarInputCount >= 1) {
			ret = fFB->swapWait((uint32_t)args->scalarInput[0]);
		}
		break;
	case 74: {              /* 0409: SupportedFrameInfo = the InfoKey names that
		* _PackAndDispatchFrameInfoNotifictionData puts into the dict for CA's
		* frame_info_callback.  _InfoKeyInitialize() asks index 0 first:
		* scalarOutput[0] = count, scalarOutput[1] = the value kept at fb+0xf38
		* (must be 1: the userlib only wires the type-3 notify port when it is 1),
		* and the 64-byte structure = NUL-terminated key name for that index
		* (it then asks 1..count-1).  Names are the keys the callback reads. */
		static const char *zkeys[3] = {
			"Presentation_time",
			"Requested_presentation",
			"Last_Fence_or_Event_Time",
		};
		uint32_t zidx = args->scalarInputCount >= 1 ? (uint32_t)args->scalarInput[0] : 0;
		if (zidx >= 3) {
			ret = kIOReturnBadArgument;
			break;
		}
		outCount = args->scalarOutputCount >= 2 ? 2 : 1;
		if (args->scalarOutputCount >= 1) {
			out[0] = 3;
		}
		if (args->scalarOutputCount >= 2) {
			out[1] = 1;
		}
		zkey74 = zkeys[zidx];
		break;
	}
	case 88:                /* SetDisplayType: accepted */
		break;
	case 27: {   /* 0390s: GetDisplayConfiguration — a minimal one-display answer */
		/* The all-zero reply (boots 383/385) makes backboardd write back a null
		* config and give up.  Put one display instance with the panel's geometry
		* at plausible offsets; the exact layout is still unknown. */
		if (args->structureOutputDescriptor == NULL && args->structureOutput != NULL &&
			args->structureOutputSize >= 0x40) {
			uint32_t *z27 = (uint32_t *)args->structureOutput;
			bzero(z27, args->structureOutputSize);
			z27[0] = 1;               /* a count? (Disp_len / display instances) */
			z27[1] = 1;               /* Ref_FB */
			z27[2] = 1;               /* Act_FB */
			z27[3] = fFB->fLogicalW;   /* width */
			z27[4] = fFB->fLogicalH;   /* height */
			z27[5] = 60;              /* refresh */
			z27[6] = 0x10;            /* some format flag */
		}
		negroni_fb_probe_sel(27);
		break;
	}
	case 68: {   /* 0390v: SwapSetEventWait — set up the FrameInfo data queue here */
		/*
		 * sel 68 (scalar=6, struct={10000, 0}) is the event-wait registration.
		 * Create the shared data queue NOW (in the calling task's context) and
		 * wire the notification port.  The queue stays in this user client.
		 */
		if (fFrameInfoQueue == NULL && fPort != MACH_PORT_NULL) {
			fFrameInfoQueue = IOSharedDataQueue::withCapacity(64 * 1024);
			if (fFrameInfoQueue != NULL) {
				fFrameInfoQueue->setNotificationPort(fPort);
							/* 0390x: map the queue memory into the calling task */
			IOMemoryDescriptor *zmd = fFrameInfoQueue->getMemoryDescriptor();
			if (zmd != NULL) {
				IOMemoryMap *zmap = zmd->createMappingInTask(fTask, 0, kIOMapAnywhere, 0, 0);
				if (zmap != NULL) {
					IOLog("NEGRONI FB: 0390x queue mapped at 0x%llx in task %p\n",
						(unsigned long long)zmap->getAddress(), fTask);
					fFrameInfoMap = zmap;   /* keep the mapping alive */
				}
			}
IOLog("NEGRONI FB: 0390v FrameInfo queue created at sel 68\n");
			}
		}
		negroni_fb_probe_sel(68);
		break;
	}
	default:
		/* 0390b Mapple: unknown selectors answer success with zeroed output; with
		 * Unsupported backboardd aborts its render setup and CA never creates a
		 * surface (black screen, swaps all carry surface id 0). */
		if ((selector == 68 || selector == 17 || selector == 27 || selector == 15 ||
		    selector == 22 || selector == 33 || selector == 84 || selector == 50) &&
		    negroni_fb_probe_sel(selector)) {
			char zps[420];
			int zpn = snprintf(zps, sizeof(zps), "zeus sel%u scal %llx %llx %llx struct %llu:",
			    selector,
			    args->scalarInputCount > 0 ? args->scalarInput[0] : 0,
			    args->scalarInputCount > 1 ? args->scalarInput[1] : 0,
			    args->scalarInputCount > 2 ? args->scalarInput[2] : 0,
			    (unsigned long long)args->structureInputSize);
			for (unsigned int zo = 0; zo + 4 <= 64 && zo + 4 <= args->structureInputSize && zpn < (int)sizeof(zps) - 16; zo += 4) {
				uint32_t zv;
				memcpy(&zv, (const uint8_t *)args->structureInput + zo, 4);
				zpn += snprintf(zps + zpn, sizeof(zps) - zpn, " %x=%x", zo, zv);
			}
			if (args->structureInputDescriptor != NULL) {
				uint8_t zdbuf[68];
				bzero(zdbuf, sizeof(zdbuf));
				IOByteCount zdn = args->structureInputDescriptor->readBytes(0, zdbuf, sizeof(zdbuf));
				zpn += snprintf(zps + zpn, sizeof(zps) - zpn, " DESC %llu:", (unsigned long long)zdn);
				for (unsigned int zo = 0; zo + 4 <= (unsigned int)zdn && zpn < (int)sizeof(zps) - 16; zo += 4) {
					uint32_t zv;
					memcpy(&zv, zdbuf + zo, 4);
					zpn += snprintf(zps + zpn, sizeof(zps) - zpn, " d%x=%x", zo, zv);
				}
			}
			negroni_log_append(zps, zpn);
		}
		break;
	}

	for (uint32_t i = 0; i < args->scalarOutputCount; i++) {
		args->scalarOutput[i] = i < outCount ? out[i] : 0;
	}
	if (args->structureOutputDescriptor == NULL && args->structureOutput != NULL) {
		bzero(args->structureOutput, args->structureOutputSize);
		if (blockLen != 0) {
			memcpy(args->structureOutput, block, blockLen);  /* 0364 */
		}
	}
	/* 0409: sel 74's key name must be written after the bzero above. */
	if (selector == 74 && zkey74 != NULL && args->structureOutput != NULL &&
	    args->structureOutputSize >= 64) {
		strlcpy((char *)args->structureOutput, zkey74, 64);
	}
	if (selector >= 64 || !(negroni_fb_logged & (1ULL << selector))) {
		if (selector < 64) {
			negroni_fb_logged |= 1ULL << selector;
		}
		char name[32];
		proc_selfname(name, sizeof(name));
		IOLog("NEGRONI FB: %s sel %u in %u/%u out %u/%u -> 0x%x\n", name, selector,
		    args->scalarInputCount, args->structureInputSize,
		    args->scalarOutputCount, args->structureOutputSize, ret);
	}
	{
		static uint32_t zsel;
		if (zsel < 300) {
			char zs[80];
			int zl = snprintf(zs, sizeof(zs), "zeus fb sel %u ret 0x%x in %u/%u out %u/%u\n", selector, ret, args->scalarInputCount, args->structureInputSize, args->scalarOutputCount, args->structureOutputSize);
			if (zl > 0) {
				negroni_log_append(zs, zl);
			}
			zsel++;
		}
	}
	return ret;
}
#endif /* NEGRONI */
