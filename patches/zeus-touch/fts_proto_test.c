/* Host unit test for the zeus FTS protocol decoders and the bit-bang SPI framing.
 *
 * Everything here is pure C99 with no kernel headers, so it runs on the build
 * host and catches decoder regressions without a device:
 *
 *     gcc -std=c99 -Wall -Wextra -O2 -o fts_proto_test fts_proto_test.c && ./fts_proto_test
 *
 * The encoders below are the inverse of the decoders under test and are written
 * straight from the vendor driver's own bit layout, not from the decoder.
 */
#include <stdio.h>
#include <string.h>

#include "fts_proto.h"
#include "gpio_spi.h"

static int failures;

#define CHECK(cond, ...)                                        \
	do {                                                    \
		if (!(cond)) {                                  \
			printf("FAIL %s:%d: ", __FILE__, __LINE__); \
			printf(__VA_ARGS__);                    \
			printf("\n");                           \
			failures++;                             \
		}                                               \
	} while (0)

/* ---- encoders: independent of the decoders ---- */

/* Super-resolution record: x and y are full 16-bit fields in bytes 2..5. */
static void enc_point_sr(uint8_t *e, uint8_t event, unsigned contact, unsigned type,
                         unsigned x, unsigned y)
{
	memset(e, 0, FTS_EVENT_SIZE);
	e[0] = event;
	e[1] = (uint8_t)(((contact & 0x0F) << 4) | (type & 0x0F));
	e[2] = (uint8_t)(x & 0xFF);
	e[3] = (uint8_t)((x >> 8) & 0xFF);
	e[4] = (uint8_t)(y & 0xFF);
	e[5] = (uint8_t)((y >> 8) & 0xFF);
}

/* Legacy record: x is 12 bits spread over e[2] and low nibble of e[3];
 * y is 12 bits in e[4] plus the high nibble of e[3]. */
static void enc_point_legacy(uint8_t *e, uint8_t event, unsigned contact, unsigned type,
                             unsigned x, unsigned y)
{
	memset(e, 0, FTS_EVENT_SIZE);
	e[0] = event;
	e[1] = (uint8_t)(((contact & 0x0F) << 4) | (type & 0x0F));
	e[2] = (uint8_t)(x & 0xFF);
	e[3] = (uint8_t)(((x >> 8) & 0x0F) | ((y & 0x0F) << 4));
	e[4] = (uint8_t)((y >> 4) & 0xFF);
}

/* ---- tests ---- */

static void test_super_resolution_decode(void)
{
	uint8_t e[FTS_EVENT_SIZE];
	struct fts_point p;

	enc_point_sr(e, FTS_EVT_ENTER_POINT, 3, 1, 1200, 2800);
	CHECK(fts_decode_point(e, 1, &p) == 0, "enter point should decode");
	CHECK(p.x == 1200, "x %u != 1200", p.x);
	CHECK(p.y == 2800, "y %u != 2800", p.y);
	CHECK(p.contact == 3, "contact %u != 3", p.contact);
	CHECK(p.type == 1, "type %u != 1", p.type);
	CHECK(p.event == FTS_EVT_ENTER_POINT, "event %#x", p.event);

	/* Full-scale zeus values: the DT says the raw space is 19140 x 21600. */
	enc_point_sr(e, FTS_EVT_MOTION_POINT, 15, 1, 19140, 21600);
	CHECK(fts_decode_point(e, 1, &p) == 0, "motion point should decode");
	CHECK(p.x == 19140, "x %u != 19140", p.x);
	CHECK(p.y == 21600, "y %u != 21600", p.y);
	CHECK(p.contact == 15, "contact %u != 15", p.contact);
}

static void test_legacy_decode(void)
{
	uint8_t e[FTS_EVENT_SIZE];
	struct fts_point p;

	enc_point_legacy(e, FTS_EVT_ENTER_POINT, 7, 2, 1439, 3199);
	CHECK(fts_decode_point(e, 0, &p) == 0, "legacy point should decode");
	CHECK(p.x == 1439, "x %u != 1439", p.x);
	CHECK(p.y == 3199, "y %u != 3199", p.y);
	CHECK(p.contact == 7, "contact %u != 7", p.contact);
	CHECK(p.type == 2, "type %u != 2", p.type);
}

static void test_event_classification(void)
{
	uint8_t e[FTS_EVENT_SIZE];
	struct fts_point p;

	memset(e, 0, sizeof(e));
	e[0] = FTS_EVT_LEAVE_POINT;
	CHECK(fts_is_point_event(e), "leave is a point event");
	CHECK(fts_decode_point(e, 1, &p) == 0, "leave should decode");

	e[0] = FTS_EVT_STATUS_UPDATE;
	CHECK(!fts_is_point_event(e), "status update is not a point event");
	CHECK(fts_decode_point(e, 1, &p) == -1, "status update must be rejected");

	e[0] = FTS_EVT_USER_REPORT;
	CHECK(fts_event_id(e) == 5, "user report id %u != 5", fts_event_id(e));

	e[0] = FTS_EVT_ERROR;
	CHECK(fts_event_id(e) == 15, "error id %u != 15", fts_event_id(e));
}

static void test_events_remaining(void)
{
	uint8_t e[FTS_EVENT_SIZE];

	memset(e, 0, sizeof(e));
	e[FTS_EVENTS_REMAINING_POS] = 0x00;
	CHECK(fts_events_remaining(e) == 0, "0 remaining");

	e[FTS_EVENTS_REMAINING_POS] = 0x05;
	CHECK(fts_events_remaining(e) == 5, "5 remaining");

	/* The count field is 5 bits, and the driver clamps to FIFO_DEPTH - 1. */
	e[FTS_EVENTS_REMAINING_POS] = 0x1F;
	CHECK(fts_events_remaining(e) == FTS_FIFO_DEPTH - 1, "31 clamps to %d",
	      FTS_FIFO_DEPTH - 1);

	/* Upper bits of the byte are not part of the count. */
	e[FTS_EVENTS_REMAINING_POS] = 0xE3;
	CHECK(fts_events_remaining(e) == 3, "0xE3 & 0x1F should be 3, got %u",
	      fts_events_remaining(e));
}

static void test_scale(void)
{
	/* fts_scale yields a pixel index: the top raw value maps to dst_px - 1. */
	CHECK(fts_scale(0, 19140, 1440) == 0, "origin maps to 0");
	CHECK(fts_scale(19140, 19140, 1440) == 1439, "top maps to 1439, got %u",
	      fts_scale(19140, 19140, 1440));
	CHECK(fts_scale(9570, 19140, 1440) == 720, "mid maps to 720, got %u",
	      fts_scale(9570, 19140, 1440));
	CHECK(fts_scale(99999, 19140, 1440) == 1439, "clamps above max");
	CHECK(fts_scale(21600, 21600, 3200) == 3199, "y top maps to 3199, got %u",
	      fts_scale(21600, 21600, 3200));
	CHECK(fts_scale(100, 0, 1440) == 0, "zero source range is safe");
	CHECK(fts_scale(100, 19140, 0) == 0, "zero destination range is safe");

	/* Every raw value must land inside the panel, never on dst_px. */
	for (unsigned v = 0; v <= 19140; v += 137) {
		if (fts_scale(v, 19140, 1440) >= 1440) {
			CHECK(0, "raw %u escaped the panel", v);
			break;
		}
	}
}

/* ---- bit-bang SPI framing, against a mock target ---- */

struct mock_bus {
	uint8_t tx_seen[64];
	unsigned tx_bits;
	unsigned cmd_bits;	/* command length; the target answers only after it */
	uint8_t rx_avail[64];
	unsigned rx_bits;
	unsigned rx_pos;
	unsigned cs_asserts;
	unsigned cs_deasserts;
	int cs_state;
	int clk_state;
	int mosi_state;
	unsigned clk_rises;
};

static void m_cs(void *ctx, int v)
{
	struct mock_bus *b = ctx;

	if (v && !b->cs_state) {
		b->cs_asserts++;
	} else if (!v && b->cs_state) {
		b->cs_deasserts++;
	}
	b->cs_state = v;
}

static void m_clk(void *ctx, int v)
{
	struct mock_bus *b = ctx;

	if (v && !b->clk_state) {
		b->clk_rises++;
		/* Target samples MOSI on the rising edge. */
		if (b->tx_bits < sizeof(b->tx_seen) * 8) {
			unsigned byte = b->tx_bits / 8;
			unsigned bit = 7 - (b->tx_bits % 8);

			if (b->mosi_state) {
				b->tx_seen[byte] |= (uint8_t)(1u << bit);
			} else {
				b->tx_seen[byte] &= (uint8_t)~(1u << bit);
			}
			b->tx_bits++;
		}
	}
	b->clk_state = v;
}

static void m_mosi(void *ctx, int v)
{
	struct mock_bus *b = ctx;

	b->mosi_state = v;
}

static int m_miso(void *ctx)
{
	struct mock_bus *b = ctx;

	/*
	 * The controller clocks all 8 command bits before any answer exists, and
	 * gs_bit samples MISO on every rising edge including those. A real part
	 * tri-states (reads as 0) until the command is complete, so the mock must
	 * not consume payload bits during that window -- otherwise the response
	 * arrives shifted by the command length.
	 */
	if (b->tx_bits <= b->cmd_bits) {
		return 0;
	}
	if (b->rx_pos >= b->rx_bits) {
		return 1;
	}
	unsigned byte = b->rx_pos / 8;
	unsigned bit = 7 - (b->rx_pos % 8);
	int v = (b->rx_avail[byte] >> bit) & 1;

	b->rx_pos++;
	return v;
}

static void m_delay(unsigned us)
{
	(void)us;
}

static void test_spi_framing(void)
{
	struct mock_bus bus;
	struct gpio_spi g;
	uint8_t tx[1] = { FTS_FIFO_CMD_READALL };
	uint8_t rx[2] = { 0, 0 };

	memset(&bus, 0, sizeof(bus));
	bus.rx_avail[0] = 0xA5;
	bus.rx_avail[1] = 0x5A;
	bus.rx_bits = 16;
	bus.cmd_bits = 8;	/* one command byte, then the answer */

	g.ctx = &bus;
	g.cs = m_cs;
	g.clk = m_clk;
	g.mosi = m_mosi;
	g.miso = m_miso;
	g.delay_us = m_delay;
	g.half_us = 0;

	CHECK(gs_xfer(&g, tx, sizeof(tx), rx, sizeof(rx)) == 0, "xfer returns 0");

	/* One chip select window for command + data, like spi_sync with two transfers. */
	CHECK(bus.cs_asserts == 1, "cs asserted %u times, want 1", bus.cs_asserts);
	CHECK(bus.cs_deasserts == 1, "cs deasserted %u times, want 1", bus.cs_deasserts);
	CHECK(bus.clk_state == 0, "clock should idle low");
	CHECK(bus.cs_state == 0, "cs should idle low");

	/* Command byte clocked out MSB first. */
	CHECK(bus.tx_bits >= 8, "target saw only %u command bits", bus.tx_bits);
	CHECK(bus.tx_seen[0] == FTS_FIFO_CMD_READALL, "command %#x != %#x",
	      bus.tx_seen[0], FTS_FIFO_CMD_READALL);

	/* Rising-edge sampling must reproduce the target's byte stream. */
	CHECK(rx[0] == 0xA5, "rx[0] %#x != 0xA5", rx[0]);
	CHECK(rx[1] == 0x5A, "rx[1] %#x != 0x5A", rx[1]);

	/* 3 bytes total => 24 rising edges. */
	CHECK(bus.clk_rises == 24, "clock rises %u, want 24", bus.clk_rises);
}

static void test_spi_msb_first_and_timing_budget(void)
{
	struct gpio_spi g;

	g.half_us = 1;
	/* 1 command byte + 8 bytes of one event = 9 bytes = 72 bits => 144 us. */
	CHECK(gs_frame_us(&g, 1, 8) == 144, "frame budget %u us, want 144",
	      gs_frame_us(&g, 1, 8));
}

int main(void)
{
	test_super_resolution_decode();
	test_legacy_decode();
	test_event_classification();
	test_events_remaining();
	test_scale();
	test_spi_framing();
	test_spi_msb_first_and_timing_budget();

	if (failures) {
		printf("\n%d check(s) FAILED\n", failures);
		return 1;
	}
	printf("all checks passed\n");
	return 0;
}
