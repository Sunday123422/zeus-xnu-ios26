/* Polled 4-wire SPI mode 0 over TLMM pins.
 *
 * QUPV3 SE4 is a GENI block: driving it needs the SE firmware, the DFS clock
 * tree and the GPI/DMA pools, and on this platform the DMA block is
 * secure-locked (the NEGRONI port gave up on QUP for the same reason and bit
 * banged I2C instead). Bit banging keeps the whole transport in one page of
 * MMIO with no firmware and no clocks.
 *
 * Frame shape matches what the FTS driver expects from spi_sync(): the caller
 * gives the command bytes and the read bytes for ONE chip-select window, which
 * is what ftsIO.c fts_writeRead() does with two transfers in one message.
 *
 * CPOL = 0, CPHA = 0: clock idles low, the target samples MOSI on the rising
 * edge, we sample MISO on the rising edge. MSB first.
 */
#ifndef ZEUS_GPIO_SPI_H
#define ZEUS_GPIO_SPI_H

#include <stdint.h>

struct gpio_spi {
	void *ctx;
	void (*cs)(void *, int);
	void (*clk)(void *, int);
	void (*mosi)(void *, int);
	int  (*miso)(void *);
	void (*delay_us)(unsigned);
	unsigned half_us;	/* half clock period; 1 => ~500 kHz */
};

/* One bit out, one bit in, inside an already asserted chip select. */
static inline int gs_bit(struct gpio_spi *g, int out)
{
	g->mosi(g->ctx, out);
	g->delay_us(g->half_us);
	g->clk(g->ctx, 1);
	int in = g->miso(g->ctx);
	g->delay_us(g->half_us);
	g->clk(g->ctx, 0);
	return in;
}

static inline void gs_tx(struct gpio_spi *g, const uint8_t *buf, uint32_t len)
{
	for (uint32_t i = 0; i < len; i++) {
		uint8_t v = buf[i];
		for (unsigned b = 0; b < 8; b++) {
			gs_bit(g, (v & 0x80) != 0);
			v = (uint8_t)(v << 1);
		}
	}
}

static inline void gs_rx(struct gpio_spi *g, uint8_t *buf, uint32_t len)
{
	for (uint32_t i = 0; i < len; i++) {
		uint8_t v = 0;
		for (unsigned b = 0; b < 8; b++) {
			v = (uint8_t)((v << 1) | (gs_bit(g, 1) ? 1 : 0));
		}
		buf[i] = v;
	}
}

/* One chip-select window: transmit tx, then clock in rx.
 * cs(1) means "assert" at the protocol layer; the board callback maps it to
 * the physical active-low CS pin.  Give the target a half period of CS setup
 * and 10 us of hold (ftsHardware.h SPI_DELAY_CS) around the frame. */
static inline int gs_xfer(struct gpio_spi *g, const uint8_t *tx, uint32_t txlen,
                          uint8_t *rx, uint32_t rxlen)
{
	g->cs(g->ctx, 1);
	g->delay_us(g->half_us ? g->half_us : 1);
	if (txlen) {
		gs_tx(g, tx, txlen);
	}
	if (rxlen) {
		gs_rx(g, rx, rxlen);
	}
	g->delay_us(10);
	g->cs(g->ctx, 0);
	return 0;
}

static inline int gs_write(struct gpio_spi *g, const uint8_t *tx, uint32_t txlen)
{
	return gs_xfer(g, tx, txlen, 0, 0);
}

static inline int gs_read(struct gpio_spi *g, uint8_t *rx, uint32_t rxlen)
{
	return gs_xfer(g, 0, 0, rx, rxlen);
}

/* Worst-case bus time for one transfer, in microseconds, for budget checks. */
static inline unsigned gs_frame_us(const struct gpio_spi *g, uint32_t txlen, uint32_t rxlen)
{
	return (unsigned)((txlen + rxlen) * 8u * 2u * g->half_us);
}

#endif /* ZEUS_GPIO_SPI_H */
