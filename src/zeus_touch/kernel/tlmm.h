/*
 * SM8450 TLMM pin control, MMIO only.
 *
 * Layout comes from the vendor kernel's pin table: drivers/pinctrl/qcom/
 * pinctrl-waipio.h in MiCode/Xiaomi_Kernel_OpenSource (zeus-s-oss):
 *
 *     #define REG_BASE 0x100000
 *     #define REG_SIZE 0x1000
 *         .ctl_reg = REG_BASE + REG_SIZE * id,      // +0
 *         .io_reg  = ...               + 4,         // +4
 *         .intr_cfg_reg = ...          + 8,         // +8
 *
 * The device tree node is pinctrl@f000000 with reg = <0x0f000000 0x1000000>
 * (confirmed by /proc/iomem: "0f000000-0fffffff : f000000.pinctrl"), so
 *
 *     pin n ctl = 0x0F000000 + 0x100000 + 0x1000*n = 0x0F100000 + 0x1000*n
 *
 * which is exactly the formula the NEGRONI port used. The base below is kept
 * in that form on purpose: same code as negroni_touch/tlmm.h, no drift.
 */
#ifndef ZEUS_TLMM_H
#define ZEUS_TLMM_H

#include <stdint.h>

#define TLMM_BASE		0x0F100000u
#define TLMM_CTL(n)		((uint32_t)(n) * 0x1000u)
#define TLMM_IO(n)		((uint32_t)(n) * 0x1000u + 4u)

#define TLMM_PULL_NONE		0u
#define TLMM_PULL_DOWN		1u
#define TLMM_PULL_UP		3u
#define TLMM_FUNC(f)		((uint32_t)(f) << 2)	/* 0 = plain GPIO */
#define TLMM_DRIVE_MA(ma)	((uint32_t)((ma) / 2 - 1) << 6)
#define TLMM_OE			(1u << 9)
#define TLMM_IN			(1u << 0)
#define TLMM_OUT		(1u << 1)

/*
 * zeus touch wiring (merged zeus FDT, /soc/spi@990000/fts@0 + qcom,spi-geni):
 *   GPIO16..19  SPI on QUPV3 SE4, function "qup4", drive 6, bias-disable
 *   GPIO20      RESET, active low      (fts,reset-gpio = <&tlmm 20 0>)
 *   GPIO21      ATTN / IRQ, active low (fts,irq-gpio   = <&tlmm 21 0x2008>)
 *   GPIO97      touch AVDD fixed-regulator enable, active high
 *               (/soc/touch_avdd_vreg: gpio = <&tlmm 0x61 0>)
 *
 * The DT lists the SPI group as one unordered pin list "gpio16..19". Which of
 * 16/17 is MISO and which is MOSI is not stated anywhere we can read without
 * the phone in hand, so the mapping is runtime data (struct zt_pins), and the
 * driver probes both orders at bring-up. See negroni_touch.c zt_probe_pin_order().
 */
#define ZT_PIN_SPI_A		16	/* MISO or MOSI, see above */
#define ZT_PIN_SPI_B		17	/* the other one */
#define ZT_PIN_SPI_CLK		18
#define ZT_PIN_SPI_CS		19
#define ZT_PIN_RESET		20
#define ZT_PIN_IRQ		21
#define ZT_PIN_AVDD_EN		97	/* touch_avdd_vreg, active high */
#define ZT_FUNC_QUP4		1

static inline void tlmm_cfg(volatile uint8_t *tlmm, unsigned pin, uint32_t cfg)
{
	*(volatile uint32_t *)(tlmm + TLMM_CTL(pin)) = cfg;
}

static inline void tlmm_out(volatile uint8_t *tlmm, unsigned pin, int high)
{
	*(volatile uint32_t *)(tlmm + TLMM_IO(pin)) = high ? TLMM_OUT : 0;
}

static inline int tlmm_in(volatile uint8_t *tlmm, unsigned pin)
{
	return (int)(*(volatile uint32_t *)(tlmm + TLMM_IO(pin)) & TLMM_IN);
}

/* Push-pull output, no pull: used for CLK / MOSI / CS and for RESET. */
static inline void tlmm_make_output(volatile uint8_t *tlmm, unsigned pin, int level)
{
	tlmm_out(tlmm, pin, level);
	tlmm_cfg(tlmm, pin, TLMM_FUNC(0) | TLMM_DRIVE_MA(6) | TLMM_PULL_NONE | TLMM_OE);
}

/* Plain input with no pull: used for MISO. */
static inline void tlmm_make_input(volatile uint8_t *tlmm, unsigned pin)
{
	tlmm_cfg(tlmm, pin, TLMM_FUNC(0) | TLMM_DRIVE_MA(2) | TLMM_PULL_NONE);
}

/* Input with pull-up: used for ATTN (active-low open-drain interrupt). */
static inline void tlmm_make_input_pullup(volatile uint8_t *tlmm, unsigned pin)
{
	tlmm_cfg(tlmm, pin, TLMM_FUNC(0) | TLMM_DRIVE_MA(2) | TLMM_PULL_UP);
}

#endif /* ZEUS_TLMM_H */
