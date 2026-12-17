/*
 * zeus (Xiaomi 12 Pro, SM8450) touch: ST FingerTipS (FTS) over bit-banged SPI.
 *
 * Replaces the reference negroni Synaptics S3908 I2C bring-up (0448-0450):
 * zeus has no S3908 on GPIO16/17 I2C, it has an ST FTS part on QUPV3 SE4:
 *
 *   GPIO16/17/18/19  SPI data/clk/cs (function qup4; 16/17 MISO/MOSI order probed)
 *   GPIO20           RESET, active low
 *   GPIO21           ATTN/IRQ, active low, pull-up
 *   GPIO97           touch_avdd_vreg enable, active high (fixed regulator)
 *   L2C / ldoc2      1.8 V dvdd rail (pm8350c_l2, 1800 mV)
 *
 * Source facts from the phone's merged zeus FDT (/soc/spi@990000/fts@0,
 * /soc/touch_avdd_vreg, rpmh-regulator-ldoc2) and the vendor SPI driver
 * (fts_spi: FTS_CMD_HW_REG_R=0xFB, FIFO_CMD_READALL=0x87, DUMMY_FIFO=1,
 *  x-max=14400, y-max=32000).
 *
 * The QUP is not programmed (firmware/DMA/DFS not set up here); TLMM GPIO
 * bit-bang keeps the transport in one MMIO mapping.  Poll ATTN every 10 ms.
 * Call negroni_touch_init() once after the scheduler is running.
 */
#if defined(ARM64_BOARD_CONFIG_NEGRONI)
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>

#include "zeus_touch/tlmm.h"
#include "zeus_touch/gpio_spi.h"
#include "zeus_touch/fts_proto.h"

extern vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern int negroni_rpmh_vreg_enable(const char *res, unsigned mv);
extern kern_return_t thread_terminate(thread_t);
extern void IOSleep(unsigned int milliseconds);
extern void negroni_hid_touch(int finger, int down, int x, int y);
extern void negroni_fp_touch(int finger, int down, int x, int y);
extern void negroni_input_boost(void);
extern void negroni_cpuperf_input(void);
void negroni_touch_init(void);

/* Map from TLMM pin 0 so the absolute-pin macros in tlmm.h apply directly. */
#define ZT_PINS_PA	TLMM_BASE
#define ZT_PINS_LEN	(TLMM_CTL(ZT_PIN_AVDD_EN) + 0x1000u)

/* Raw FTS space (zeus DT, with fts,support-super-resolution = 1). */
#define ZT_RAW_X_MAX	14400u
#define ZT_RAW_Y_MAX	32000u
/* NegroniHIDTouch presents the 1125x2436 logical canvas (logical 0447). */
#define ZT_PANEL_W	1125
#define ZT_PANEL_H	2436
#define ZT_MAX_CONTACTS	10

#define ZT_RESET_MS	10u
#define ZT_BOOT_MS	20u
#define ZT_READY_MS	600u

struct zt_pins {
	unsigned miso, mosi, clk, cs, reset, irq;
};

static struct {
	int log;
	int super_resolution;
	unsigned half_us;
	unsigned poll_ms;
	struct zt_pins pins;
	volatile uint8_t *tlmm;
	struct gpio_spi bus;
	unsigned raw_x_max, raw_y_max;
	uint32_t active;
	int x[16], y[16];
	unsigned dbg_ev;
	unsigned hb_polls;
	unsigned hb_ev;
	unsigned hb_pts;
	uint64_t hb_next;
	bool started;
} zt = {
	.super_resolution = 1,
	.half_us = 1,
	.poll_ms = 10,
	.pins = { 16, 17, 18, 19, 20, 21 },
	.raw_x_max = ZT_RAW_X_MAX,
	.raw_y_max = ZT_RAW_Y_MAX,
};

/* ---- pin plumbing ---- */

/*
 * Busy-wait for the SPI half period.  XNU delay() blocks the thread on a timer
 * wakeup when called outside a spin/preemption-disabled context; called once
 * per bit that turned the 500 kHz bit-bang into thousands of timer interrupts
 * per second.  Spin on the timebase instead.
 */
static void
zt_delay_us(unsigned us)
{
	uint64_t interval = 0, deadline;

	if (!us) {
		us = 1;
	}
	clock_interval_to_absolutetime_interval(us, NSEC_PER_USEC, &interval);
	deadline = mach_absolute_time() + interval;
	while (mach_absolute_time() < deadline) {
		__asm__ volatile("nop");
	}
}

static void
zt_cs(void *ctx, int v)
{
	(void)ctx;
	/* Protocol layer asserts with 1; the FTS CS line is active low. */
	tlmm_out(zt.tlmm, zt.pins.cs, v ? 0 : 1);
}

static void
zt_clk(void *ctx, int v)
{
	(void)ctx;
	tlmm_out(zt.tlmm, zt.pins.clk, v);
}

static void
zt_mosi(void *ctx, int v)
{
	(void)ctx;
	tlmm_out(zt.tlmm, zt.pins.mosi, v);
}

static int
zt_miso(void *ctx)
{
	(void)ctx;
	return tlmm_in(zt.tlmm, zt.pins.miso);
}

static int
zt_attn(void)
{
	return tlmm_in(zt.tlmm, zt.pins.irq);
}

static void
zt_pin_output(unsigned pin, int level, unsigned ma)
{
	tlmm_out(zt.tlmm, pin, level);
	tlmm_cfg(zt.tlmm, pin, TLMM_FUNC(0) | TLMM_DRIVE_MA(ma) | TLMM_PULL_NONE | TLMM_OE);
}

static void
zt_spi_pins_setup(void)
{
	/* Make both data pins inputs first so swapping MISO/MOSI cannot fight. */
	tlmm_make_input(zt.tlmm, ZT_PIN_SPI_A);
	tlmm_make_input(zt.tlmm, ZT_PIN_SPI_B);
	tlmm_make_input(zt.tlmm, zt.pins.miso);
	zt_pin_output(zt.pins.clk, 0, 6);
	zt_pin_output(zt.pins.cs, 1, 6);	/* idle high (active low) */
	zt_pin_output(zt.pins.mosi, 0, 6);
	zt_pin_output(zt.pins.reset, 0, 8);	/* hold reset low */
	tlmm_make_input_pullup(zt.tlmm, zt.pins.irq);
}

static void
zt_reset_line(int high)
{
	tlmm_out(zt.tlmm, zt.pins.reset, high);
}

/* ---- FTS SPI protocol (vendor ftsIO.c fts_writeReadU8UX shape) ---- */

/*
 * Read 2-byte chip ID: one CS window [0xFB, 0x20,0x00,0x00,0x00] then 3 read
 * bytes; DUMMY_FIFO=1 means the first read byte is discarded (fts.c:5390).
 */
static void
zt_read_chip_id(uint8_t out[2])
{
	uint8_t cmd[1 + FTS_ADDR_SIZE_HW_REG] = {
		FTS_CMD_HW_REG_R,
		(uint8_t)(FTS_ADDR_DCHIP_ID >> 24),
		(uint8_t)(FTS_ADDR_DCHIP_ID >> 16),
		(uint8_t)(FTS_ADDR_DCHIP_ID >> 8),
		(uint8_t)(FTS_ADDR_DCHIP_ID),
	};
	uint8_t buf[1 + 2] = { 0, 0, 0 };

	out[0] = 0;
	out[1] = 0;
	gs_xfer(&zt.bus, cmd, sizeof(cmd), buf, sizeof(buf));
	if (FTS_DUMMY_FIFO) {
		out[0] = buf[1];
		out[1] = buf[2];
	} else {
		out[0] = buf[0];
		out[1] = buf[1];
	}
}

static int
zt_chip_id_known(const uint8_t id[2])
{
	if (id[0] != FTS_DCHIP_ID_0) {
		return 0;
	}
	return id[1] == FTS_DCHIP_ID_1_A || id[1] == FTS_DCHIP_ID_1_B ||
	       id[1] == FTS_DCHIP_ID_1_C || id[1] == FTS_DCHIP_ID_1_D;
}

/*
 * FIFO read: one command byte 0x87, then 1 dummy byte + n*8 event bytes
 * (vendor fts.c fts_event_handler / pollForEvent).  Copies the n events.
 */
static int
zt_read_fifo(unsigned n, uint8_t *out)
{
	uint8_t cmd = FTS_FIFO_CMD_READALL;
	uint8_t buf[1 + FTS_EVENT_SIZE * FTS_FIFO_DEPTH];

	if (n == 0 || n > FTS_FIFO_DEPTH) {
		return -1;
	}
	gs_xfer(&zt.bus, &cmd, 1, buf, 1 + n * FTS_EVENT_SIZE);
	if (FTS_DUMMY_FIFO) {
		for (unsigned i = 0; i < n * FTS_EVENT_SIZE; i++) {
			out[i] = buf[1 + i];
		}
	} else {
		for (unsigned i = 0; i < n * FTS_EVENT_SIZE; i++) {
			out[i] = buf[i];
		}
	}
	return 0;
}

/* Poll the FIFO for the CONTROLLER_READY (0x03) event after reset. */
static int
zt_wait_ready(unsigned ms)
{
	unsigned tries = ms / 10u;

	if (!tries) {
		tries = 1;
	}
	for (unsigned i = 0; i < tries; i++) {
		uint8_t ev[FTS_EVENT_SIZE];

		if (zt_read_fifo(1, ev) == 0) {
			if (ev[0] == FTS_EVT_CONTROLLER_READY) {
				return 0;
			}
			if (zt.log && ev[0] != FTS_EVT_NOEVENT && ev[0] != 0xff && i < 6) {
				printf("ZEUS TOUCH: wait ev %02x %02x %02x %02x %02x %02x %02x %02x\n",
				    ev[0], ev[1], ev[2], ev[3], ev[4], ev[5], ev[6], ev[7]);
			}
		}
		IOSleep(10);
	}
	return -1;
}

static int
zt_send_cmd3(uint8_t b0, uint8_t b1, uint8_t b2, const char *name)
{
	uint8_t cmd[3] = { b0, b1, b2 };
	int rc = gs_write(&zt.bus, cmd, sizeof(cmd));

	printf("ZEUS TOUCH: %s -> %02x %02x %02x rc=%d\n", name, b0, b1, b2, rc);
	return rc;
}

static int
zt_set_active_mode(void)
{
	return zt_send_cmd3(FTS_CMD_SCAN_MODE, FTS_SCAN_MODE_ACTIVE,
	    FTS_ACTIVE_MULTI_TOUCH, "scan active");
}

/*
 * Xiaomi's fts_resume_work sends these on screen-on after setScanMode
 * (decompiled from the phone's own vendor fts_touch_spi.ko, driver spi
 * ver 5.2.4.1):
 *   A2 02 01  fts_write_charge_status(2)  wired charging noise profile
 *   C0 20 00  fts_set_report_rate(0)      report rate 0 (vendor log 120 Hz default)
 *   C0 18 01  fts_up_interrups_mode(1)    "up interrupts mode" enable
 * The last one is the missing piece: after our bare reset the controller
 * still answered chip-ID/FIFO commands but never raised touch events; vendor
 * issues C0 18 01 on every resume.  See docs/ERROR-LEDGER.md FT-9.
 */
static void
zt_vendor_resume_setup(void)
{
	zt_send_cmd3(0xA2, 0x02, 0x01, "charge wired");
	zt_send_cmd3(0xC0, 0x20, 0x00, "report rate 0");
	zt_send_cmd3(0xC0, 0x18, 0x01, "up interrupts mode");
}

static void
zt_release_all(void)
{
	for (unsigned id = 0; id < ZT_MAX_CONTACTS; id++) {
		uint32_t bit = 1u << id;

		if (zt.active & bit) {
			negroni_hid_touch((int)id, 0, zt.x[id], zt.y[id]);
			negroni_fp_touch((int)id, 0, zt.x[id], zt.y[id]);
		}
	}
	zt.active = 0;
}

/*
 * Drain all events queued in one interrupt batch.  Contacts are tracked by
 * ENTER/MOTION/LEAVE events; absence from a batch does not lift a finger.
 */
static int
zt_drain_events(void)
{
	uint8_t ev[FTS_EVENT_SIZE];
	uint8_t rest[FTS_EVENT_SIZE * (FTS_FIFO_DEPTH - 1)];
	unsigned remaining;
	int handled = 0;

	if (zt_read_fifo(1, ev) < 0) {
		return -1;
	}
	if (ev[0] != FTS_EVT_NOEVENT) {
		zt.hb_ev++;
	}
	remaining = fts_events_remaining(ev);
	if (zt.log && ev[0] != FTS_EVT_NOEVENT && zt.dbg_ev < 256) {
		zt.dbg_ev++;
		printf("ZEUS TOUCH: ev %02x %02x %02x %02x %02x %02x %02x %02x rem=%u attn=%d\n",
		    ev[0], ev[1], ev[2], ev[3], ev[4], ev[5], ev[6], ev[7],
		    remaining, zt_attn());
	}
	if (remaining) {
		if (zt_read_fifo(remaining, rest) < 0) {
			return -1;
		}
	}
	for (unsigned i = 0; i <= remaining; i++) {
		const uint8_t *e = i ? &rest[(i - 1) * FTS_EVENT_SIZE] : ev;
		struct fts_point p;
		unsigned id, eid;
		uint32_t bit;

		if (e[0] == FTS_EVT_NOEVENT) {
			break;
		}
		if (i && zt.log && zt.dbg_ev < 256) {
			zt.dbg_ev++;
			printf("ZEUS TOUCH: ev[%u] %02x %02x %02x %02x %02x %02x %02x %02x\n",
			    i, e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7]);
		}
		if (!fts_is_point_event(e)) {
			continue;
		}
		if (fts_decode_point(e, zt.super_resolution, &p) < 0) {
			continue;
		}
		if (p.contact >= ZT_MAX_CONTACTS) {
			if (zt.log) {
				printf("ZEUS TOUCH: contact %u out of range ev %02x %02x\n",
				    p.contact, e[0], e[1]);
			}
			continue;
		}
		id = p.contact;
		bit = 1u << id;
		eid = fts_event_id(e);
		if (eid == (FTS_EVT_LEAVE_POINT >> 4)) {
			if (zt.active & bit) {
				negroni_hid_touch((int)id, 0, zt.x[id], zt.y[id]);
				negroni_fp_touch((int)id, 0, zt.x[id], zt.y[id]);
				zt.active &= ~bit;
				handled++;
				if (zt.log) {
					printf("ZEUS TOUCH: contact %u up (attn=%d)\n", id, zt_attn());
				}
			}
			continue;
		}
		int x = (int)fts_scale(p.x, zt.raw_x_max, ZT_PANEL_W);
		int y = (int)fts_scale(p.y, zt.raw_y_max, ZT_PANEL_H);

		if (!(zt.active & bit) || x != zt.x[id] || y != zt.y[id]) {
			negroni_hid_touch((int)id, 1, x, y);
			negroni_fp_touch((int)id, 1, x, y);
			negroni_input_boost();
			negroni_cpuperf_input();
			if (zt.log && !(zt.active & bit)) {
				printf("ZEUS TOUCH: contact %u down %d,%d (raw %u,%u attn=%d)\n",
				    id, x, y, p.x, p.y, zt_attn());
			}
		}
		zt.x[id] = x;
		zt.y[id] = y;
		zt.active |= bit;
		handled++;
	}
	return handled;
}

/* ---- bring-up ---- */

static int
zt_power_up(void)
{
	int rc = EBUSY;

	/* DT: reset low before rails, dvdd (ldoc2 1.8 V), 1 ms, avdd (GPIO97), 5 ms. */
	zt_pin_output(ZT_PIN_RESET, 0, 8);
	zt_pin_output(ZT_PIN_AVDD_EN, 0, 2);
	for (unsigned i = 0; i < 40 && rc == EBUSY; i++) {
		rc = negroni_rpmh_vreg_enable("ldoc2", 1800);
		if (rc == EBUSY) {
			IOSleep(50);
		}
	}
	printf("ZEUS TOUCH: ldoc2 1800 mV vote rc=%d\n", rc);
	IOSleep(1);
	tlmm_out(zt.tlmm, ZT_PIN_AVDD_EN, 1);
	IOSleep(5);
	IOSleep(10);
	printf("ZEUS TOUCH: avdd gpio97=%d reset=%d attn=%d\n",
	    (int)((*(volatile uint32_t *)(zt.tlmm + TLMM_IO(ZT_PIN_AVDD_EN)) >> 1) & 1),
	    (int)((*(volatile uint32_t *)(zt.tlmm + TLMM_IO(ZT_PIN_RESET)) >> 1) & 1),
	    zt_attn());
	return rc;
}

static int
zt_probe_order(const struct zt_pins *p)
{
	uint8_t id[2];
	int idok, ready;

	zt.pins = *p;
	zt_spi_pins_setup();
	IOSleep(ZT_RESET_MS);
	zt_reset_line(1);
	IOSleep(ZT_BOOT_MS);
	zt_read_chip_id(id);
	idok = zt_chip_id_known(id);
	ready = zt_wait_ready(ZT_READY_MS);
	printf("ZEUS TOUCH: MISO=gpio%u MOSI=gpio%u id %02x %02x (%s) ready=%d\n",
	    zt.pins.miso, zt.pins.mosi, id[0], id[1], idok ? "ok" : "bad", ready);
	return idok || ready == 0;
}

static void
zt_thread(void *arg, wait_result_t result)
{
	unsigned delay_s = 5;
	(void)arg;
	(void)result;

	(void)PE_parse_boot_argn("negronitouchdelay", &delay_s, sizeof(delay_s));
	printf("NEGRONI TOUCH: zeus ST FTS SPI driver, starting in %u s\n", delay_s);
	IOSleep(delay_s * 1000u);

	zt.tlmm = (volatile uint8_t *)ml_io_map(ZT_PINS_PA, ZT_PINS_LEN);
	if (!zt.tlmm) {
		printf("ZEUS TOUCH: TLMM mapping failed\n");
		goto out;
	}
	(void)PE_parse_boot_argn("zeusspihalfus", &zt.half_us, sizeof(zt.half_us));
	(void)PE_parse_boot_argn("zeustouchsuperres", &zt.super_resolution,
	    sizeof(zt.super_resolution));
	(void)PE_parse_boot_argn("zeustouchpoll", &zt.poll_ms, sizeof(zt.poll_ms));
	if (!zt.half_us) {
		zt.half_us = 1;
	}
	if (zt.poll_ms < 2 || zt.poll_ms > 100) {
		zt.poll_ms = zt.poll_ms < 2 ? 2 : 100;
	}
	zt.bus.ctx = &zt;
	zt.bus.cs = zt_cs;
	zt.bus.clk = zt_clk;
	zt.bus.mosi = zt_mosi;
	zt.bus.miso = zt_miso;
	zt.bus.delay_us = zt_delay_us;
	zt.bus.half_us = zt.half_us;

	printf("ZEUS TOUCH: FTS bit-banged SPI, half %u us, poll %u ms, raw %ux%u -> %dx%d\n",
	    zt.half_us, zt.poll_ms, zt.raw_x_max, zt.raw_y_max, ZT_PANEL_W, ZT_PANEL_H);

	/* Power sequence once: rails must be up before the first reset release. */
	zt_pin_output(zt.pins.reset, 0, 8);
	zt_power_up();

	{
		static const struct zt_pins order[2] = {
			{ 16, 17, 18, 19, 20, 21 },
			{ 17, 16, 18, 19, 20, 21 },
		};
		int found = 0;

		for (unsigned i = 0; i < 2 && !found; i++) {
			if (zt_probe_order(&order[i])) {
				found = 1;
			}
		}
		if (!found) {
			printf("ZEUS TOUCH: no FTS answer on SE4 pins 16..19; stopping\n");
			goto out;
		}
	}
	zt_set_active_mode();
	zt_vendor_resume_setup();
	printf("ZEUS TOUCH: running, MISO=gpio%u MOSI=gpio%u, poll %u ms on ATTN\n",
	    zt.pins.miso, zt.pins.mosi, zt.poll_ms);

	unsigned total_pts = 0;
	unsigned errors = 0;
	unsigned hb_last_ev = 0;
	unsigned hb_last_pts = total_pts;
	zt.hb_next = mach_absolute_time();
	{
		uint64_t interval = 0;
		clock_interval_to_absolutetime_interval(5000, NSEC_PER_MSEC, &interval);
		zt.hb_next += interval;
	}
	for (;;) {
		zt.hb_polls++;
		/*
		 * Poll the FIFO unconditionally: the DT IRQ flags say active-low
		 * level, but the observed GPIO21 line reads low while the FIFO is
		 * empty and is not a reliable gate.  One 0x87 read costs ~150 us
		 * busy-wait at 500 kHz; 10 ms polling is ~1.5% of one CPU.
		 */
		int n = zt_drain_events();

		if (n > 0) {
			errors = 0;
			total_pts += (unsigned)n;
			continue;
		}
		if (n < 0) {
			if (++errors >= 10) {
				printf("ZEUS TOUCH: read errors, releasing contacts\n");
				zt_release_all();
				errors = 0;
			}
		} else {
			errors = 0;
		}
		IOSleep(zt.poll_ms);
		if (zt.log && mach_absolute_time() >= zt.hb_next) {
			uint8_t hid[2] = { 0, 0 };
			uint64_t interval = 0;
			zt_read_chip_id(hid);
			printf("ZEUS TOUCH: hb polls=%u ev=%u(+%u) pts=%u(+%u) active=%#x attn=%d id=%02x%02x ctl16=%08x ctl17=%08x ctl18=%08x ctl19=%08x ctl20=%08x ctl21=%08x io21=%08x avdd=%08x\n",
			    zt.hb_polls, zt.hb_ev, zt.hb_ev - hb_last_ev, total_pts, total_pts - hb_last_pts,
			    zt.active, zt_attn(), hid[0], hid[1],
			    *(volatile uint32_t *)(zt.tlmm + TLMM_CTL(16)),
			    *(volatile uint32_t *)(zt.tlmm + TLMM_CTL(17)),
			    *(volatile uint32_t *)(zt.tlmm + TLMM_CTL(18)),
			    *(volatile uint32_t *)(zt.tlmm + TLMM_CTL(19)),
			    *(volatile uint32_t *)(zt.tlmm + TLMM_CTL(20)),
			    *(volatile uint32_t *)(zt.tlmm + TLMM_CTL(21)),
			    *(volatile uint32_t *)(zt.tlmm + TLMM_IO(21)),
			    *(volatile uint32_t *)(zt.tlmm + TLMM_IO(ZT_PIN_AVDD_EN)));
			hb_last_ev = zt.hb_ev;
			hb_last_pts = total_pts;
			clock_interval_to_absolutetime_interval(5000, NSEC_PER_MSEC, &interval);
			zt.hb_next = mach_absolute_time() + interval;
		}
	}
out:
	(void)thread_terminate(current_thread());
	thread_block(THREAD_CONTINUE_NULL);
}

void
negroni_touch_init(void)
{
	int enabled = 1;
	int log = 0;
	thread_t thread;

	if (zt.started) {
		return;
	}
	zt.started = true;
	(void)PE_parse_boot_argn("negronitouch", &enabled, sizeof(enabled));
	(void)PE_parse_boot_argn("negronitouchlog", &log, sizeof(log));
	(void)PE_parse_boot_argn("zeustouchlog", &log, sizeof(log));
	zt.log = log;
	if (!enabled) {
		printf("NEGRONI TOUCH: disabled (negronitouch=0)\n");
		return;
	}
	kern_return_t kr = kernel_thread_start(zt_thread, NULL, &thread);
	if (kr == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		printf("NEGRONI TOUCH: kernel_thread_start failed %d\n", kr);
	}
}
#endif /* ARM64_BOARD_CONFIG_NEGRONI */
