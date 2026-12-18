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

/* Map from TLMM pin 0 so the absolute-pin macros in tlmm.h apply directly.
 * Extend to pin 207: the PM8008J (touch AVDD LDO3) sits on i2c@994000
 * (qupv3_se5_i2c, GPIO206/207) and is enabled over that bus. */
#define ZT_PINS_PA	TLMM_BASE
#define ZT_PINS_LEN	(TLMM_CTL(208))
#define ZT_PM8008J_I2C_ADDR	0x0du
#define ZT_PM8008J_GPIO_EN	11u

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

static uint8_t zt_sysinfo[1 + 208];

/* ---- pin plumbing ---- */

/*
 * Busy-wait for the SPI half period.  XNU delay() blocks the thread on a timer
 * wakeup when called outside a spin/preemption-disabled context; called once
 * per bit that turned the 500 kHz bit-bang into thousands of timer interrupts
 * per second.  Spin on the timebase instead.
 */
static inline uint64_t
zt_cntpct(void)
{
	uint64_t v;
	__asm__ volatile("mrs %0, cntpct_el0" : "=r" (v));
	return v;
}

static uint64_t
zt_cntfrq(void)
{
	uint64_t v;
	__asm__ volatile("mrs %0, cntfrq_el0" : "=r" (v));
	return v ? v : 19200000ULL;
}

/*
 * Busy-wait on the physical arch counter.  mach_absolute_time() is
 * ml_get_hwclock() + this CPU's cpu_base_timebase; if the secondary CPU's
 * base is wrong/zero the delay loop below never terminates and the touch
 * thread spins at 100% CPU (boots 534/535 truncated ~50 s).  CNTPCT_EL0 is
 * the same counter on every CPU under Gunyah and always advances.
 */
static void
zt_delay_us(unsigned us)
{
	uint64_t start, ticks;

	if (!us) {
		us = 1;
	}
	ticks = (zt_cntfrq() / 1000000ULL) * (uint64_t)us;
	if (!ticks) {
		ticks = 1;
	}
	start = zt_cntpct();
	while (zt_cntpct() - start < ticks) {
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

/* ---- PM8008J (touch AVDD = pm8008j_l3, 3.3V) over bit-banged I2C5 ---- */

struct zt_i2c {
	unsigned sda;
	unsigned scl;
};

static void
zi_line(struct zt_i2c *b, unsigned pin, int release)
{
	/* Open-drain: latch 0, drive low only by enabling OE; release = input + pull-up.
	 * GPIO206/207 are EGPIO-capable (CTL bit11 egpio_present); normal TLMM
	 * functions must also set bit12 egpio_enable to claim the pin, otherwise
	 * the IO latch/OE below is ignored and the lines stay in the previous mux. */
	tlmm_out(zt.tlmm, pin, 0);
	tlmm_cfg(zt.tlmm, pin, TLMM_FUNC(0) | TLMM_DRIVE_MA(2) | TLMM_PULL_UP |
	    (1u << 12) | (release ? 0u : TLMM_OE));
	(void)*(volatile uint32_t *)(zt.tlmm + TLMM_CTL(pin));
}

static int
zi_get(volatile uint8_t *tlmm, unsigned pin)
{
	return (int)(*(volatile uint32_t *)(tlmm + TLMM_IO(pin)) & TLMM_IN);
}

static int
zi_scl_high(struct zt_i2c *b)
{
	zi_line(b, b->scl, 1);
	for (unsigned n = 0; n < 1000; n++) {
		if (zi_get(zt.tlmm, b->scl)) {
			zt_delay_us(5);
			return 0;
		}
		zt_delay_us(1);
	}
	return -4;
}

static void
zi_scl_low(struct zt_i2c *b)
{
	zi_line(b, b->scl, 0);
	zt_delay_us(5);
}

static int
zi_stop(struct zt_i2c *b)
{
	zi_scl_low(b);
	zi_line(b, b->sda, 0);
	zt_delay_us(5);
	int rc = zi_scl_high(b);
	zi_line(b, b->sda, 1);
	zt_delay_us(5);
	return rc;
}

static int
zi_byte(struct zt_i2c *b, uint8_t v)
{
	for (unsigned i = 0; i < 8; i++) {
		zi_line(b, b->sda, (v & 0x80) != 0);
		zt_delay_us(5);
		int rc = zi_scl_high(b);
		if (rc) {
			return rc;
		}
		zi_scl_low(b);
		v <<= 1;
	}
	zi_line(b, b->sda, 1);
	zt_delay_us(5);
	int rc = zi_scl_high(b);
	if (rc) {
		return rc;
	}
	int nack = zi_get(zt.tlmm, b->sda);
	zi_scl_low(b);
	return nack ? -2 : 0;
}

static int
zi_start(struct zt_i2c *b, uint8_t addr, int read)
{
	zi_line(b, b->sda, 1);
	int rc = zi_scl_high(b);
	if (rc) {
		return rc;
	}
	if (!zi_get(zt.tlmm, b->sda)) {
		return -3;
	}
	zi_line(b, b->sda, 0);
	zt_delay_us(5);
	zi_scl_low(b);
	return zi_byte(b, (uint8_t)((addr << 1) | read));
}

static int
zi_restart(struct zt_i2c *b, uint8_t addr, int read)
{
	zi_line(b, b->sda, 1);
	zt_delay_us(5);
	int rc = zi_scl_high(b);
	if (rc) {
		return rc;
	}
	if (!zi_get(zt.tlmm, b->sda)) {
		return -3;
	}
	zi_line(b, b->sda, 0);
	zt_delay_us(5);
	zi_scl_low(b);
	return zi_byte(b, (uint8_t)((addr << 1) | read));
}

static int
zi_read_byte(struct zt_i2c *b, int last)
{
	uint8_t v = 0;
	zi_line(b, b->sda, 1);
	for (unsigned bit = 0; bit < 8; bit++) {
		int rc = zi_scl_high(b);
		if (rc) {
			return rc;
		}
		v = (uint8_t)((v << 1) | !!zi_get(zt.tlmm, b->sda));
		zi_scl_low(b);
	}
	zi_line(b, b->sda, last ? 1 : 0);
	zt_delay_us(5);
	int rc = zi_scl_high(b);
	zi_scl_low(b);
	zi_line(b, b->sda, 1);
	return rc ? rc : (int)v;
}

static int
zi_write_reg(struct zt_i2c *b, uint8_t addr, uint16_t reg, const uint8_t *data, unsigned n)
{
	uint8_t buf[4];
	if (n > 2) {
		return -1;
	}
	buf[0] = (uint8_t)(reg >> 8);
	buf[1] = (uint8_t)reg;
	for (unsigned i = 0; i < n; i++) {
		buf[2 + i] = data[i];
	}
	int rc = zi_start(b, addr, 0);
	for (unsigned i = 0; !rc && i < n + 2; i++) {
		rc = zi_byte(b, buf[i]);
	}
	int stop = zi_stop(b);
	return rc ? rc : stop;
}

static int
zi_read_reg(struct zt_i2c *b, uint8_t addr, uint16_t reg, uint8_t *out, unsigned n)
{
	int rc = zi_start(b, addr, 0);
	if (!rc) {
		rc = zi_byte(b, (uint8_t)(reg >> 8));
	}
	if (!rc) {
		rc = zi_byte(b, (uint8_t)reg);
	}
	if (!rc) {
		rc = zi_restart(b, addr, 1);
	}
	for (unsigned i = 0; !rc && i < n; i++) {
		int v = zi_read_byte(b, i + 1 == n);
		if (v < 0) {
			rc = v;
		} else {
			out[i] = (uint8_t)v;
		}
	}
	int stop = zi_stop(b);
	return rc ? rc : stop;
}

static void
zt_pm8008j_avdd(void)
{
	static const unsigned orders[2][2] = { { 206, 207 }, { 207, 206 } };
	struct zt_i2c b;
	int chosen = -1;

	/* pinctrl pm8008j_active: GPIO11 output-high (PM8008J chip enable). */
	tlmm_out(zt.tlmm, ZT_PM8008J_GPIO_EN, 1);
	tlmm_cfg(zt.tlmm, ZT_PM8008J_GPIO_EN,
	    TLMM_FUNC(0) | TLMM_DRIVE_MA(2) | TLMM_PULL_NONE | TLMM_OE);
	zt_delay_us(5000);
	printf("ZEUS TOUCH: PM8008J gpio11 ctl=%08x io=%08x i2c206/207 ctl=%08x/%08x io=%08x/%08x\n",
	    *(volatile uint32_t *)(zt.tlmm + TLMM_CTL(ZT_PM8008J_GPIO_EN)),
	    *(volatile uint32_t *)(zt.tlmm + TLMM_IO(ZT_PM8008J_GPIO_EN)),
	    *(volatile uint32_t *)(zt.tlmm + TLMM_CTL(206)),
	    *(volatile uint32_t *)(zt.tlmm + TLMM_CTL(207)),
	    *(volatile uint32_t *)(zt.tlmm + TLMM_IO(206)),
	    *(volatile uint32_t *)(zt.tlmm + TLMM_IO(207)));

	for (unsigned o = 0; o < 2 && chosen < 0; o++) {
		uint8_t en = 0, vlo = 0, vhi = 0;
		b.sda = orders[o][0];
		b.scl = orders[o][1];
		zi_line(&b, b.sda, 1);
		zi_line(&b, b.scl, 1);
		zt_delay_us(5);
		printf("ZEUS TOUCH: PM8008J lines sda=%u ctl=%08x io=%08x scl=%u ctl=%08x io=%08x\n",
		    b.sda,
		    *(volatile uint32_t *)(zt.tlmm + TLMM_CTL(b.sda)),
		    *(volatile uint32_t *)(zt.tlmm + TLMM_IO(b.sda)),
		    b.scl,
		    *(volatile uint32_t *)(zt.tlmm + TLMM_CTL(b.scl)),
		    *(volatile uint32_t *)(zt.tlmm + TLMM_IO(b.scl)));
		int id = zi_start(&b, 0x0cu, 0);
		int idstop = zi_stop(&b);
		int r0 = zi_read_reg(&b, ZT_PM8008J_I2C_ADDR, 0x4246, &en, 1);
		int r1 = zi_read_reg(&b, ZT_PM8008J_I2C_ADDR, 0x4240, &vlo, 1);
		int r2 = zi_read_reg(&b, ZT_PM8008J_I2C_ADDR, 0x4241, &vhi, 1);
		printf("ZEUS TOUCH: PM8008J try sda=%u scl=%u id0c=%d/%d en(4246) rc=%d=%02x v(4240)=%d/%02x %d/%02x\n",
		    b.sda, b.scl, id, idstop, r0, en, r1, vlo, r2, vhi);
		if (r0 == 0) {
			chosen = (int)o;
			if (!(en & 0x80) || ((unsigned)vlo | ((unsigned)vhi << 8)) != 3300u) {
				uint8_t v[2] = { 0xe4, 0x0c }; /* 3300 mV LE16 */
				int wv = zi_write_reg(&b, ZT_PM8008J_I2C_ADDR, 0x4240, v, 2);
				uint8_t en2 = (uint8_t)(en | 0x80);
				int we = zi_write_reg(&b, ZT_PM8008J_I2C_ADDR, 0x4246, &en2, 1);
				uint8_t enr = 0, vlor = 0, vhir = 0;
				int rr = zi_read_reg(&b, ZT_PM8008J_I2C_ADDR, 0x4246, &enr, 1);
				int rv1 = zi_read_reg(&b, ZT_PM8008J_I2C_ADDR, 0x4240, &vlor, 1);
				int rv2 = zi_read_reg(&b, ZT_PM8008J_I2C_ADDR, 0x4241, &vhir, 1);
				printf("ZEUS TOUCH: PM8008J write v rc=%d en rc=%d -> read en=%d/%02x v=%d/%02x %d/%02x\n",
				    wv, we, rr, enr, rv1, vlor, rv2, vhir);
			} else {
				printf("ZEUS TOUCH: PM8008J LDO3 already on (en=0x80, 3300 mV)\n");
			}
		}
	}
	if (chosen < 0) {
		printf("ZEUS TOUCH: PM8008J not reachable on i2c5 GPIO206/207\n");
	} else {
		zt_delay_us(5000);
	}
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
zt_hard_reset(const char *tag)
{
	zt_reset_line(0);
	IOSleep(10);
	zt_reset_line(1);
	int ready = zt_wait_ready(ZT_READY_MS);
	printf("ZEUS TOUCH: hard reset (%s) ready=%d attn=%d\n", tag, ready, zt_attn());
	return ready;
}

/* Read vendor touchmode data: C1 05 -> 7 bytes (vendor fts_read_touchmode_data). */
static void
zt_read_touchmode(void)
{
	uint8_t cmd[2] = { 0xC1, 0x05 };
	uint8_t val[7] = { 0 };
	gs_xfer(&zt.bus, cmd, sizeof(cmd), val, sizeof(val));
	printf("ZEUS TOUCH: touchmode C1 05 -> %02x %02x %02x %02x %02x %02x %02x\n",
	    val[0], val[1], val[2], val[3], val[4], val[5], val[6]);
}

/* zeus touch FW diagnostic: read a 4-byte-address HW register through 0xFB. */
static void
zt_read_hw_reg(uint32_t addr, uint8_t *out, unsigned n)
{
	uint8_t cmd[1 + 4] = {
		FTS_CMD_HW_REG_R,
		(uint8_t)(addr >> 24), (uint8_t)(addr >> 16),
		(uint8_t)(addr >> 8), (uint8_t)addr,
	};
	uint8_t buf[1 + 8] = { 0 };

	if (n > 8) {
		n = 8;
	}
	gs_xfer(&zt.bus, cmd, sizeof(cmd), buf, 1 + n);
	for (unsigned i = 0; i < n; i++) {
		out[i] = buf[1 + i];
	}
}

static void
zt_fw_diag(void)
{
	static uint8_t sys[1 + 208];
	uint8_t crc[2] = { 0, 0 };
	uint8_t cmd[3] = { 0xA7, 0x00, 0x00 };
	unsigned i;

	zt_read_hw_reg(0x20000078u, crc, 1);
	printf("ZEUS TOUCH: DIAG CRC reg=%02x mask=%02x\n", crc[0], crc[0] & 0x03);
	for (i = 0; i < sizeof(sys); i++) {
		sys[i] = 0;
	}
	gs_xfer(&zt.bus, cmd, sizeof(cmd), sys, sizeof(sys));
	memcpy(zt_sysinfo, sys, sizeof(zt_sysinfo));
	printf("ZEUS TOUCH: DIAG SYS hdr=%02x %02x %02x %02x fw=%04x cfg=%04x proj=%04x cx=%04x afe=%02x/%02x/%02x proto=%02x\n",
	    sys[1], sys[2], sys[3], sys[4],
	    (unsigned)sys[1 + 16] | ((unsigned)sys[1 + 17] << 8),
	    (unsigned)sys[1 + 20] | ((unsigned)sys[1 + 21] << 8),
	    (unsigned)sys[1 + 22] | ((unsigned)sys[1 + 23] << 8),
	    (unsigned)sys[1 + 24] | ((unsigned)sys[1 + 25] << 8),
	    sys[1 + 28], sys[1 + 29], sys[1 + 30], sys[1 + 31]);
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
	if (zt.log && ev[0] == FTS_EVT_NOEVENT && zt.dbg_ev < 8) {
		zt.dbg_ev++;
		printf("ZEUS TOUCH: empty %02x %02x %02x %02x %02x %02x %02x %02x\n",
		    ev[0], ev[1], ev[2], ev[3], ev[4], ev[5], ev[6], ev[7]);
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
	/* kernel-160: FTS AVDD = pm8008j_l3, whose parent input is pm8350c_bob
	 * (RPMH bobc1, 3296 mV, DT init-mode 0).  Linux's regulator core enables the
	 * parent automatically; we must vote it before enabling LDO3, otherwise the
	 * LDO has no input (digital VDD is ldoc2 so SPI/firmware still work but the
	 * analog AFE never reports touches). */
	{
		int brc = EBUSY;
		for (unsigned i = 0; i < 40 && brc == EBUSY; i++) {
			brc = negroni_rpmh_vreg_enable("bobc1", 3296);
			if (brc == EBUSY) {
				IOSleep(50);
			}
		}
		printf("ZEUS TOUCH: bobc1 3296 mV mode0 (pm8350c_bob -> pm8008j_l3 VIN) vote rc=%d\n", brc);
	}
	IOSleep(1);
	/* Real fts@0 avdd-supply is pm8008j_l3 (PM8008J LDO3 3.3 V on i2c5).
	 * TWRP shows touch_avdd_vreg (GPIO97) disabled/unused, so keep GPIO97 low. */
	zt_pm8008j_avdd();
	printf("ZEUS TOUCH: gpio97 left low ctl=%08x io=%08x\n",
	    *(volatile uint32_t *)(zt.tlmm + TLMM_CTL(ZT_PIN_AVDD_EN)),
	    *(volatile uint32_t *)(zt.tlmm + TLMM_IO(ZT_PIN_AVDD_EN)));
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

/* kernel-162: drain pending FIFO events, clear pending IRQ latch with vendor
 * clear_interrupt (FA 20 00 00 29 02), then send the TWRP touch_report
 * lock-scan command A0 03 12 (touchmode bytes 0-1 become 03 12 like the
 * working vendor state in TWRP). */
static void
zt_settle(const char *tag)
{
	/* k163: give the chip time to enqueue every echo before draining; in GY
	 * (200 ms delay) clear_interrupt raised ATTN 0->1, in GZ (immediate
	 * drain) it did not. */
	IOSleep(250);
	for (int i = 0; i < 24; i++) {
		(void)zt_drain_events();
		IOSleep(5);
	}
	printf("ZEUS TOUCH: settle %s drained attn=%d\n", tag, zt_attn());
	zt_read_touchmode();
	{
		uint8_t cirq[6] = { 0xFA, 0x20, 0x00, 0x00, 0x29, 0x02 };
		gs_write(&zt.bus, cirq, sizeof(cirq));
	}
	IOSleep(10);
	printf("ZEUS TOUCH: settle %s clearirq+10ms attn=%d\n", tag, zt_attn());
	IOSleep(100);
	printf("ZEUS TOUCH: settle %s clearirq+110ms attn=%d\n", tag, zt_attn());
	/* kernel-168: keep normal SCAN_MODE_ACTIVE (no A0 03 12 lock mode) so the
	 * firmware touch engine stays in multi-touch reporting mode. */
	zt_read_touchmode();
	printf("ZEUS TOUCH: settle %s active kept done attn=%d\n", tag, zt_attn());
}

static void
zt_dump_hwregs(const char *tag)
{
	uint8_t v[4];
	for (uint32_t a = 0x20000000u; a < 0x20000100u; a += 4) {
		zt_read_hw_reg(a, v, 4);
		printf("ZEUS TOUCH: REG %s %08x=%02x%02x%02x%02x\n", tag, a, v[0], v[1], v[2], v[3]);
	}
}

/* kernel-165: read SysInfo channel lengths + MS raw frame buffer (A7 addr)
 * and print statistics/first values to compare analog AFE health with TWRP. */
static void
zt_raw_frame_probe(void)
{
	static uint8_t fbuf[1 + 2048];
	uint8_t *sbuf = zt_sysinfo;
	unsigned tx = sbuf[1 + 84], rx = sbuf[1 + 85], key = sbuf[1 + 86], fl = sbuf[1 + 87];
	unsigned raw = sbuf[1 + 136] | ((unsigned)sbuf[1 + 137] << 8);
	unsigned filt = sbuf[1 + 138] | ((unsigned)sbuf[1 + 139] << 8);
	unsigned stren = sbuf[1 + 140] | ((unsigned)sbuf[1 + 141] << 8);
	unsigned base = sbuf[1 + 142] | ((unsigned)sbuf[1 + 143] << 8);
	unsigned resx = sbuf[1 + 80] | ((unsigned)sbuf[1 + 81] << 8);
	unsigned resy = sbuf[1 + 82] | ((unsigned)sbuf[1 + 83] << 8);
	printf("ZEUS TOUCH: SYSPARSE hdr=%02x%02x tx=%u rx=%u key=%u force=%u raw=%04x filt=%04x stren=%04x base=%04x res=%ux%u bytes84=%02x%02x%02x%02x\n",
	    sbuf[1], sbuf[2], tx, rx, key, fl, raw, filt, stren, base, resx, resy,
	    sbuf[1 + 84], sbuf[1 + 85], sbuf[1 + 86], sbuf[1 + 87]);
	if (tx == 0 || rx == 0 || tx * rx > 1024 || raw == 0) {
		return;
	}
	unsigned words = tx * rx, nbytes = words * 2;
	uint8_t rcmd[3] = { 0xA7, (uint8_t)(raw >> 8), (uint8_t)raw };
	memset(fbuf, 0, 1 + nbytes);
	gs_xfer(&zt.bus, rcmd, 3, fbuf, 1 + nbytes);
	int mn = 32767, mx = -32768;
	long sum = 0;
	unsigned nz = 0;
	for (unsigned i = 0; i < words; i++) {
		int16_t v = (int16_t)(fbuf[1 + 2 * i] | ((uint16_t)fbuf[2 + 2 * i] << 8));
		if (v < mn) mn = v;
		if (v > mx) mx = v;
		sum += v;
		if (v) nz++;
	}
	printf("ZEUS TOUCH: RAWF tx=%u rx=%u words=%u nz=%u min=%d max=%d mean=%ld first16=",
	    tx, rx, words, nz, mn, mx, words ? sum / (long)words : 0L);
	for (unsigned i = 0; i < 16 && i < words; i++) {
		int16_t v = (int16_t)(fbuf[1 + 2 * i] | ((uint16_t)fbuf[2 + 2 * i] << 8));
		printf(" %d", v);
	}
	printf("\n");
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
	zt_fw_diag();
	/*
	 * Mirror the vendor probe captured from TWRP dmesg:
	 *   SysInfo -> fts_get_lockdown_info -> fts_crc_check (system reset)
	 *   -> fts_fw_update (system reset + NO UPDATE) -> fts_init_sensing:
	 *      fts_mode_handler(ON): A0 00 01 then gesture A2 03 00 00 00 03
	 *      A0 00 00, 50ms, A0 00 01
	 *   then fts_read_touchmode_data (C1 05).
	 * Notice the vendor resets the chip twice after SysInfo and does NOT
	 * send the extra C0 14/18/20 commands at probe time.
	 */
	printf("ZEUS TOUCH: lockdown cmd A4 06 70\n");
	{
		uint8_t lock[3] = { 0xA4, 0x06, 0x70 };
		gs_write(&zt.bus, lock, sizeof(lock));
	}
	IOSleep(10);
	(void)zt_hard_reset("crc_check");
	(void)zt_hard_reset("fw_update");
	zt_set_active_mode();
	{
		uint8_t ges[6] = { 0xA2, 0x03, 0x00, 0x00, 0x00, 0x03 };
		gs_write(&zt.bus, ges, sizeof(ges));
		printf("ZEUS TOUCH: gesture -> a2 03 00 00 00 03 rc=0 attn=%d\n", zt_attn());
	}
	zt_send_cmd3(0xA0, 0x00, 0x00, "sense off");
	IOSleep(50);
	zt_set_active_mode();
	printf("ZEUS TOUCH: init sensing done attn=%d\n", zt_attn());
	zt_read_touchmode();
	IOSleep(2);
	/*
	 * kernel-158: with PM8008J AVDD fixed (kernel-153), now also replay the
	 * vendor resume extras that were only ever sent in kernel-151 before the
	 * rail was truly up (A2 02 01 charge wired, C0 20 00 report rate,
	 * C0 18 01 up interrupts mode), then re-assert scan active.
	 */
	zt_vendor_resume_setup();
	zt_set_active_mode();
	printf("ZEUS TOUCH: resume extras done attn=%d\n", zt_attn());
	printf("ZEUS TOUCH: running, MISO=gpio%u MOSI=gpio%u, poll %u ms on ATTN\n",
	    zt.pins.miso, zt.pins.mosi, zt.poll_ms);

	zt_settle("init");
	zt_dump_hwregs("init");
	zt_raw_frame_probe();

	unsigned total_pts = 0;
	unsigned errors = 0;
	unsigned attn_low = 0;
	unsigned hb_last_ev = 0;
	unsigned hb_last_pts = total_pts;
	unsigned reinit_count = 0;
	uint64_t next_reinit = zt_cntpct() + zt_cntfrq() * 20ULL;
	zt.hb_next = zt_cntpct() + (zt_cntfrq() * 5ULL);
	for (;;) {
		zt.hb_polls++;
		/*
		 * kernel-159: touch init runs ~t=40 s, before the display panel is
		 * powered on (~t=180-190 s in 706). If the touch AFE/panel needs the
		 * LCM rails up, re-run the init sequence periodically while no point
		 * has ever been seen.
		 */
		if (total_pts == 0 && reinit_count < 40 && zt_cntpct() >= next_reinit) {
			reinit_count++;
			next_reinit = zt_cntpct() + zt_cntfrq() * 20ULL;
			printf("ZEUS TOUCH: periodic reinit #%u (no points yet)\n", reinit_count);
			(void)zt_hard_reset("periodic");
			zt_set_active_mode();
			{
				uint8_t ges[6] = { 0xA2, 0x03, 0x00, 0x00, 0x00, 0x03 };
				gs_write(&zt.bus, ges, sizeof(ges));
			}
			zt_send_cmd3(0xA0, 0x00, 0x00, "sense off");
			IOSleep(50);
			zt_set_active_mode();
			zt_read_touchmode();
			zt_vendor_resume_setup();
			zt_set_active_mode();
			printf("ZEUS TOUCH: periodic reinit #%u done attn=%d\n", reinit_count, zt_attn());
			zt_settle("periodic");
			if (reinit_count == 1) {
				zt_dump_hwregs("p1");
				zt_raw_frame_probe();
			}
			if (reinit_count == 10) {
				zt_raw_frame_probe();
			}
		}
		/*
		 * Poll the FIFO unconditionally: the DT IRQ flags say active-low
		 * level, but the observed GPIO21 line reads low while the FIFO is
		 * empty and is not a reliable gate.  One 0x87 read costs ~150 us
		 * busy-wait at 500 kHz; 10 ms polling is ~1.5% of one CPU.
		 */
		int n = zt_drain_events();
		if (zt_attn() == 0) {
			attn_low++;
		}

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
		if (zt.log && zt_cntpct() >= zt.hb_next) {
			uint8_t hid[2] = { 0, 0 };
			uint64_t interval = 0;
			zt_read_chip_id(hid);
			zt_raw_frame_probe();
			printf("ZEUS TOUCH: hb polls=%u ev=%u(+%u) pts=%u(+%u) active=%#x attn=%d attnlow=%u id=%02x%02x ctl16=%08x ctl17=%08x ctl18=%08x ctl19=%08x ctl20=%08x ctl21=%08x io21=%08x avdd=%08x\n",
			    zt.hb_polls, zt.hb_ev, zt.hb_ev - hb_last_ev, total_pts, total_pts - hb_last_pts,
			    zt.active, zt_attn(), attn_low, hid[0], hid[1],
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
			attn_low = 0;
			zt.hb_next = zt_cntpct() + (zt_cntfrq() * 5ULL);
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
