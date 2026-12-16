/* ST FingerTipS (FTS) FIFO protocol: constants and decoders.
 *
 * Pure C99, no kernel headers, so the decoders can be unit tested on the host
 * (see fts_proto_test.c). Every constant carries the line it came from in
 * MiCode/Xiaomi_Kernel_OpenSource branch zeus-s-oss, which is the driver this
 * phone actually runs.
 *
 * Source files:
 *   drivers/input/touchscreen/fts_spi/fts_lib/ftsHardware.h
 *   drivers/input/touchscreen/fts_spi/fts_lib/ftsSoftware.h
 *   drivers/input/touchscreen/fts_spi/fts.c
 */
#ifndef ZEUS_FTS_PROTO_H
#define ZEUS_FTS_PROTO_H

#include <stdint.h>

/* ---- commands (ftsSoftware.h / ftsHardware.h, SPI branch) ---- */
#define FTS_CMD_SCAN_MODE	0xA0	/* ftsSoftware.h:56 */
#define FTS_CMD_FEATURE		0xA2	/* ftsSoftware.h:64 */
#define FTS_CMD_SYSTEM		0xA4	/* ftsSoftware.h:72 */
#define FTS_CMD_HW_REG_R	0xFB	/* ftsHardware.h SPI branch: 0xFB (I2C uses 0xFA) */
#define FTS_CMD_HW_REG_W	0xFA	/* ftsHardware.h SPI branch: 0xFA */
#define FTS_FIFO_CMD_READALL	0x87	/* ftsHardware.h SPI branch: 0x87 (I2C uses 0x86) */
#define FTS_DUMMY_FIFO		1	/* ftsHardware.h SPI branch: first read byte is dummy */
#define FTS_DUMMY_FRAMEBUFFER	1	/* ftsHardware.h SPI branch */

#define FTS_SCAN_MODE_ACTIVE	0x00	/* ftsSoftware.h: ~88 */
#define FTS_ACTIVE_MULTI_TOUCH	0x01	/* ftsSoftware.h: ~99 */
#define FTS_SYSTEM_LOAD_SYS_INFO 0x01	/* ftsSoftware.h:238 */

#define FTS_ADDR_SIZE_HW_REG	4	/* ftsCore.h ADDR_SIZE_HW_REG = BITS_32 */
#define FTS_ADDR_DCHIP_ID	0x20000000u	/* ftsHardware.h:204, 4-byte HW register address */
#define FTS_ADDR_SYSTEM_RESET	0x20000024u	/* ftsHardware.h:190 */
#define FTS_SYSTEM_RESET_VALUE	0x81
#define FTS_DCHIP_ID_0		0x36	/* ftsHardware.h:28-38, LSB shared by all parts */
#define FTS_DCHIP_ID_1_A	0x39
#define FTS_DCHIP_ID_1_B	0x40	/* SALIXP (this source tree defines SALIXP) */
#define FTS_DCHIP_ID_1_C	0x48
#define FTS_DCHIP_ID_1_D	0x50

/* ---- FIFO geometry ---- */
#define FTS_EVENT_SIZE		8	/* ftsHardware.h:128 */
#define FTS_FIFO_DEPTH		32	/* ftsHardware.h:129 */
#define FTS_EVENTS_REMAINING_POS 7	/* fts.c:4750 */
#define FTS_EVENTS_REMAINING_MASK 0x1F	/* fts.c:4751 */

/* ---- event ids: whole first byte, low nibble carries sub-info ---- */
#define FTS_EVT_NOEVENT		0x00	/* ftsSoftware.h:273 */
#define FTS_EVT_CONTROLLER_READY 0x03	/* ftsSoftware.h:274 */
#define FTS_EVT_ENTER_POINT	0x13	/* ftsSoftware.h:275 */
#define FTS_EVT_MOTION_POINT	0x23	/* ftsSoftware.h:276 */
#define FTS_EVT_LEAVE_POINT	0x33	/* ftsSoftware.h:277 */
#define FTS_EVT_STATUS_UPDATE	0x43	/* ftsSoftware.h:278 */
#define FTS_EVT_USER_REPORT	0x53	/* ftsSoftware.h:279 */
#define FTS_EVT_DEBUG		0xE3	/* ftsSoftware.h:280 */
#define FTS_EVT_ERROR		0xF3	/* ftsSoftware.h:281 */

/* fts.c:4793 dispatches on event[0] >> 4 */
static inline unsigned fts_event_id(const uint8_t *e)
{
	return (unsigned)e[0] >> 4;
}

static inline int fts_is_point_event(const uint8_t *e)
{
	unsigned id = fts_event_id(e);
	return id == (FTS_EVT_ENTER_POINT >> 4) ||
	       id == (FTS_EVT_MOTION_POINT >> 4) ||
	       id == (FTS_EVT_LEAVE_POINT >> 4);
}

/* Number of further events queued behind this one, already clamped to the FIFO. */
static inline unsigned fts_events_remaining(const uint8_t *e)
{
	unsigned n = e[FTS_EVENTS_REMAINING_POS] & FTS_EVENTS_REMAINING_MASK;

	return n > FTS_FIFO_DEPTH - 1 ? FTS_FIFO_DEPTH - 1 : n;
}

struct fts_point {
	unsigned event;		/* whole first byte, e.g. FTS_EVT_MOTION_POINT */
	unsigned contact;	/* touch id, 0..15 */
	unsigned type;		/* low nibble of byte 1 */
	unsigned x, y;		/* raw IC coordinates */
	unsigned major, minor;	/* contact ellipse, from bytes 0/6/7 */
};

/*
 * Decode one 8-byte FIFO record into a point.
 *
 * Two coordinate encodings exist and the DT bit picks between them
 * (zeus has fts,support-super-resolution = 1, so the 16-bit branch is live):
 *
 *   super resolution:  x = e[3] << 8 | e[2],  y = e[5] << 8 | e[4]
 *   legacy 12-bit:     x = (e[3] & 0x0F) << 8 | e[2]
 *                      y = e[4] << 4 | (e[3] & 0xF0) >> 4
 *
 * Reference: fts.c:3860-3866 (fts_enter_pointer_event_handler).
 * Returns 0 on success, -1 if the record is not a point event.
 */
static inline int fts_decode_point(const uint8_t *e, int super_resolution, struct fts_point *out)
{
	if (!fts_is_point_event(e)) {
		return -1;
	}
	out->event = e[0];
	out->type = (unsigned)e[1] & 0x0F;
	out->contact = ((unsigned)e[1] & 0xF0) >> 4;
	if (super_resolution) {
		out->x = ((unsigned)e[3] << 8) | e[2];
		out->y = ((unsigned)e[5] << 8) | e[4];
	} else {
		out->x = (((unsigned)e[3] & 0x0F) << 8) | e[2];
		out->y = ((unsigned)e[4] << 4) | (((unsigned)e[3] & 0xF0) >> 4);
	}
	out->major = (((unsigned)e[0] & 0x0C) << 2) | (((unsigned)e[6] & 0xF0) >> 4);
	out->minor = (((unsigned)e[7] & 0xC0) >> 2) | ((unsigned)e[6] & 0x0F);
	return 0;
}

/*
 * Map a raw IC coordinate onto a pixel *index*, i.e. the result is always in
 * [0, dst_px - 1]. Reporting dst_px itself would be one past the last pixel and
 * would put a touch on the wrong scanline at the very edge.
 */
static inline unsigned fts_scale(unsigned v, unsigned src_max, unsigned dst_px)
{
	unsigned px;

	if (src_max == 0 || dst_px == 0) {
		return 0;
	}
	if (v > src_max) {
		v = src_max;
	}
	px = (unsigned)(((uint64_t)v * (uint64_t)dst_px) / (uint64_t)src_max);
	return px < dst_px ? px : dst_px - 1;
}

#endif /* ZEUS_FTS_PROTO_H */
