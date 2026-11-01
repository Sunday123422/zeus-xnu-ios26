/*
 * zeus (Xiaomi 12 Pro, SM8450) touch: ST FingerTipS over bit-banged SPI.
 *
 * Why bit-bang: the touch controller sits on QUPV3 SE4 (spi@990000). Driving a
 * GENI SE needs the SE firmware, the DFS clock tree and the GPI/DMA pools, and
 * on this platform the DMA block is secure-locked. The NEGRONI port hit the
 * same wall and moved its I2C touch onto plain TLMM pins; this does the same for
 * SPI, which is a strictly simpler protocol (no open drain, no ACK, no clock
 * stretching).
 *
 * Wiring, from the phone's own dtbo (fragment@32 fts-pri@0, compatible
 * "st,spi-pri") and the waipio SE4 pin groups:
 *
 *   GPIO16/17   SPI data (which is MISO and which is MOSI is NOT in the DT --
 *               the group is an unordered list "gpio16..19", so we probe both)
 *   GPIO18      SPI clock
 *   GPIO19      SPI chip select
 *   GPIO20      RESET, active low
 *   GPIO21      ATTN, active low
 *
 * Unlike negroni this driver starts the IC itself (reset low, 10 ms, release,
 * wait for firmware boot) instead of relying on Mu having left it powered.
 *
 * Poll loop rather than interrupts for the first bring-up: a GPIO-to-GIC IRQ
 * route would need the interrupt-map plumbing that no other driver here has yet,
 * and at 10 ms polling the cost is one MISO read per idle tick.
 *
 * Call once the scheduler is running.
 */
#include <stdint.h>
#include <string.h>

#include <mach/vm_types.h>

#include "zeus_touch/tlmm.h"
#include "zeus_touch/gpio_spi.h"
#include "zeus_touch/fts_proto.h"

extern void IOSleep(unsigned int milliseconds);
extern void delay(int usec);
extern void *ml_io_map(vm_offset_t phys, vm_size_t size);
extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_len);
extern void negroni_hid_touch(int id, int down, int x, int y);

/* Display panel is 1440x3200 (wm size); the IC reports in its own raw space. */
#define ZT_PANEL_W		1440
#define ZT_PANEL_H		3200
/* fts,x-max / fts,y-max from the DT; used until the IC's own value is read. */
#define ZT_RAW_X_MAX		19140
#define ZT_RAW_Y_MAX		21600
#define ZT_MAX_CONTACTS		10

/* TLMM window covering GPIO16..23 in one mapping. */
#define ZT_PINS_PA		(TLMM_BASE + TLMM_CTL(16))
#define ZT_PINS_LEN		0x8000u

#define ZT_POLL_MS		10
#define ZT_RESET_MS		10
#define ZT_BOOT_MS		200

struct zt_pins {
	unsigned miso, mosi, clk, cs, reset, irq;
};

static struct {
	int log;
	unsigned half_us;
	int super_resolution;
	struct zt_pins pins;
	vm_offset_t tlmm_pa;
	volatile uint8_t *tlmm;
	struct gpio_spi bus;
	unsigned raw_x_max, raw_y_max;
	uint32_t active;
	int x[16], y[16];
} zt = {
	.half_us = 1,			/* ~500 kHz; raise once the link is proven */
	.super_resolution = 1,		/* fts,support-super-resolution = 1 */
	.pins = { 16, 17, 18, 19, 20, 21 },
	.raw_x_max = ZT_RAW_X_MAX,
	.raw_y_max = ZT_RAW_Y_MAX,
};

/* ---- pin plumbing ---- */

static unsigned zt_pin(unsigned n)
{
	return (unsigned)(n - 16u) * 0x1000u;
}

static void zt_cs(void *ctx, int v)
{
	(void)ctx;
	*(volatile uint32_t *)(zt.tlmm + zt_pin(zt.pins.cs) + 4) = v ? TLMM_OUT : 0;
}

static void zt_clk(void *ctx, int v)
{
	(void)ctx;
	*(volatile uint32_t *)(zt.tlmm + zt_pin(zt.pins.clk) + 4) = v ? TLMM_OUT : 0;
}

static void zt_mosi(void *ctx, int v)
{
	(void)ctx;
	*(volatile uint32_t *)(zt.tlmm + zt_pin(zt.pins.mosi) + 4) = v ? TLMM_OUT : 0;
}

static int zt_miso(void *ctx)
{
	(void)ctx;
	return (int)(*(volatile uint32_t *)(zt.tlmm + zt_pin(zt.pins.miso) + 4) & TLMM_IN);
}

static void zt_delay_us(unsigned us)
{
	delay((int)(us ? us : 1));
}

static int zt_attn(void)
{
	return (int)(*(volatile uint32_t *)(zt.tlmm + zt_pin(zt.pins.irq) + 4) & TLMM_IN);
}

static void zt_reset_line(int high)
{
	*(volatile uint32_t *)(zt.tlmm + zt_pin(zt.pins.reset) + 4) = high ? TLMM_OUT : 0;
}

static void zt_pins_setup(void)
{
	/* Idle levels first so the IC never sees a clock edge before CS is set up. */
	zt_reset_line(0);
	tlmm_cfg(zt.tlmm, zt.pins.reset,
	         TLMM_FUNC(0) | TLMM_DRIVE_MA(6) | TLMM_PULL_NONE | TLMM_OE);
	tlmm_make_output(zt.tlmm, zt.pins.cs, 0);
	tlmm_make_output(zt.tlmm, zt.pins.clk, 0);
	tlmm_make_output(zt.tlmm, zt.pins.mosi, 0);
	tlmm_make_input(zt.tlmm, zt.pins.miso);
	tlmm_make_input(zt.tlmm, zt.pins.irq);
}

/* ---- FTS protocol ---- */

/*
 * HW register read: FTS_CMD_HW_REG_R + 16-bit address, then the value.
 * ftsIO.c fts_writeReadU8UX() with BITS_16 and ADDR_DCHIP_ID.
 */
static int zt_read_chip_id(uint8_t out[2])
{
	uint8_t cmd[3] = {
		FTS_CMD_HW_REG_R,
		(uint8_t)(FTS_ADDR_DCHIP_ID >> 8),
		(uint8_t)(FTS_ADDR_DCHIP_ID & 0xFF),
	};

	memset(out, 0, 2);
	return gs_xfer(&zt.bus, cmd, sizeof(cmd), out, 2);
}

static int zt_chip_id_known(const uint8_t id[2])
{
	if (id[0] != FTS_DCHIP_ID_0) {
		return 0;
	}
	return id[1] == FTS_DCHIP_ID_1_A || id[1] == FTS_DCHIP_ID_1_B ||
	       id[1] == FTS_DCHIP_ID_1_C || id[1] == FTS_DCHIP_ID_1_D;
}

/* Set active scanning with multi-touch enabled (ftsSoftware.h 0xA0). */
static int zt_set_active_mode(void)
{
	uint8_t cmd[3] = { FTS_CMD_SCAN_MODE, FTS_SCAN_MODE_ACTIVE, FTS_ACTIVE_MULTI_TOUCH };

	return gs_write(&zt.bus, cmd, sizeof(cmd));
}

/*
 * Drain the FIFO and report points. Returns the number of point events handled,
 * or -1 on a bus error.
 */
static int zt_drain_events(void)
{
	const uint8_t readall = FTS_FIFO_CMD_READALL;
	uint8_t ev[FTS_EVENT_SIZE];
	uint8_t rest[FTS_EVENT_SIZE * (FTS_FIFO_DEPTH - 1)];
	int points = 0;
	uint32_t mask = 0;

	/* First record carries the count of the ones queued behind it. */
	if (gs_xfer(&zt.bus, &readall, 1, ev, sizeof(ev)) < 0) {
		return -1;
	}
	unsigned remaining = fts_events_remaining(ev);
	if (remaining) {
		if (gs_xfer(&zt.bus, &readall, 1, rest, remaining * FTS_EVENT_SIZE) < 0) {
			return -1;
		}
	}

	for (unsigned i = 0; i <= remaining; i++) {
		const uint8_t *e = i ? &rest[(i - 1) * FTS_EVENT_SIZE] : ev;
		struct fts_point p;

		if (e[0] == FTS_EVT_NOEVENT) {
			break;
		}
		if (fts_decode_point(e, zt.super_resolution, &p) < 0) {
			continue;
		}
		if (p.contact >= ZT_MAX_CONTACTS) {
			continue;
		}
		if (fts_event_id(e) == (FTS_EVT_LEAVE_POINT >> 4)) {
			continue;	/* handled by the "not seen" sweep below */
		}
		int x = (int)fts_scale(p.x, zt.raw_x_max, ZT_PANEL_W);
		int y = (int)fts_scale(p.y, zt.raw_y_max, ZT_PANEL_H);

		mask |= 1u << p.contact;
		if (!(zt.active & (1u << p.contact)) || x != zt.x[p.contact] || y != zt.y[p.contact]) {
			negroni_hid_touch((int)p.contact, 1, x, y);
			if (zt.log && !(zt.active & (1u << p.contact))) {
				printf("ZEUS TOUCH: contact %u down %d,%d (raw %u,%u)\n",
				       p.contact, x, y, p.x, p.y);
			}
		}
		zt.x[p.contact] = x;
		zt.y[p.contact] = y;
		points++;
	}

	/* Anything that was down and is not in this batch has lifted. */
	for (unsigned id = 0; id < ZT_MAX_CONTACTS; id++) {
		uint32_t bit = 1u << id;

		if ((zt.active & bit) && !(mask & bit)) {
			negroni_hid_touch((int)id, 0, zt.x[id], zt.y[id]);
			if (zt.log) {
				printf("ZEUS TOUCH: contact %u up\n", id);
			}
		}
	}
	zt.active = mask;
	return points;
}

/* ---- bring-up ---- */

/*
 * The DT lists the SE4 pin group as "gpio16 gpio17 gpio18 gpio19" without
 * saying which of the first two is MISO. Try 16 = MISO first (Qualcomm's usual
 * data0 = MISO ordering), then the other way round.
 */
static int zt_probe_pin_order(void)
{
	static const struct zt_pins order[2] = {
		{ 16, 17, 18, 19, 20, 21 },
		{ 17, 16, 18, 19, 20, 21 },
	};
	uint8_t id[2];

	for (unsigned i = 0; i < 2; i++) {
		zt.pins = order[i];
		zt_pins_setup();
		zt_reset_line(0);
		IOSleep(ZT_RESET_MS);
		zt_reset_line(1);
		IOSleep(ZT_BOOT_MS);
		if (zt_read_chip_id(id) >= 0 && zt_chip_id_known(id)) {
			printf("ZEUS TOUCH: chip id %02x %02x, MISO=gpio%u MOSI=gpio%u\n",
			       id[0], id[1], zt.pins.miso, zt.pins.mosi);
			return 0;
		}
		printf("ZEUS TOUCH: no answer with MISO=gpio%u MOSI=gpio%u (id %02x %02x)\n",
		       zt.pins.miso, zt.pins.mosi, id[0], id[1]);
	}
	return -1;
}

/* Read the IC's own resolution so we never depend on the DT's raw space. */
static void zt_read_resolution(void)
{
	uint8_t cmd[3] = {
		FTS_CMD_SYSTEM,
		FTS_SYSTEM_LOAD_SYS_INFO,
		0x00,
	};
	uint8_t info[16];

	memset(info, 0, sizeof(info));
	if (gs_xfer(&zt.bus, cmd, sizeof(cmd), info, sizeof(info)) < 0) {
		return;
	}
	/*
	 * Layout is firmware dependent; only trust an obviously sane pair, and keep
	 * the DT values otherwise. Not fatal: scaling still works either way, it
	 * just may not reach the last pixel.
	 */
	unsigned xmax = ((unsigned)info[2] << 8) | info[3];
	unsigned ymax = ((unsigned)info[4] << 8) | info[5];

	if (xmax > 1000 && ymax > 1000 && xmax != ymax) {
		zt.raw_x_max = xmax;
		zt.raw_y_max = ymax;
		printf("ZEUS TOUCH: IC reports %ux%u\n", xmax, ymax);
	}
}

static void zt_release_all(void)
{
	for (unsigned id = 0; id < ZT_MAX_CONTACTS; id++) {
		if (zt.active & (1u << id)) {
			negroni_hid_touch((int)id, 0, zt.x[id], zt.y[id]);
		}
	}
	zt.active = 0;
}

void
zeus_touch_start(void)
{
	zt.tlmm_pa = ZT_PINS_PA;
	zt.tlmm = (volatile uint8_t *)ml_io_map(zt.tlmm_pa, ZT_PINS_LEN);
	if (!zt.tlmm) {
		printf("ZEUS TOUCH: TLMM mapping failed\n");
		return;
	}
	(void)PE_parse_boot_argn("zeustouchlog", &zt.log, sizeof(zt.log));
	(void)PE_parse_boot_argn("zeusspihalfus", &zt.half_us, sizeof(zt.half_us));
	(void)PE_parse_boot_argn("zeustouchsuperres", &zt.super_resolution,
	                         sizeof(zt.super_resolution));
	if (!zt.half_us) {
		zt.half_us = 1;
	}

	zt.bus.ctx = &zt;
	zt.bus.cs = zt_cs;
	zt.bus.clk = zt_clk;
	zt.bus.mosi = zt_mosi;
	zt.bus.miso = zt_miso;
	zt.bus.delay_us = zt_delay_us;
	zt.bus.half_us = zt.half_us;

	printf("ZEUS TOUCH: FTS over bit-banged SPI, half period %u us, attn=%d\n",
	       zt.half_us, zt_attn());

	if (zt_probe_pin_order() < 0) {
		printf("ZEUS TOUCH: no FTS part on SE4 pins 16..19; stopping\n");
		return;
	}
	zt_read_resolution();
	zt_set_active_mode();

	printf("ZEUS TOUCH: running, raw %ux%u -> %dx%d, poll %d ms on ATTN\n",
	       zt.raw_x_max, zt.raw_y_max, ZT_PANEL_W, ZT_PANEL_H, ZT_POLL_MS);

	unsigned errors = 0;

	for (;;) {
		if (!zt_attn()) {
			if (zt_drain_events() < 0) {
				if (++errors >= 5) {
					printf("ZEUS TOUCH: bus dead, releasing contacts\n");
					zt_release_all();
					errors = 0;
				}
			} else {
				errors = 0;
			}
			continue;
		}
		IOSleep(ZT_POLL_MS);
	}
}
