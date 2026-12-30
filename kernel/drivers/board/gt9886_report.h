/* Pure Goodix GT9886 (Normandy) frame validation. No bus or device access here. */
#ifndef _DARWIN_GT9886_REPORT_H
#define _DARWIN_GT9886_REPORT_H

#include <stddef.h>
#include <stdint.h>

#define DARWIN_GT9886_MAX_CONTACTS 10u
#define DARWIN_GT9886_POINT_BYTES  8u
#define DARWIN_GT9886_FIRST_BYTES  12u
#define DARWIN_GT9886_READY        0x80u
#define DARWIN_GT9886_REQUEST      0x40u
#define DARWIN_GT9886_PEN          0x80u

enum darwin_gt9886_result {
	DARWIN_GT9886_BAD_FRAME = -1,
	DARWIN_GT9886_NO_REPORT = 0,
	DARWIN_GT9886_REPORT = 1,
	DARWIN_GT9886_UNSUPPORTED_REQUEST = 2,
};

struct darwin_gt9886_frame {
	uint16_t active;
	uint16_t x[DARWIN_GT9886_MAX_CONTACTS];
	uint16_t y[DARWIN_GT9886_MAX_CONTACTS];
	uint16_t width[DARWIN_GT9886_MAX_CONTACTS];
};

/* A ready frame: status/count, 8 bytes per contact, key and checksum. A one-contact and an
 * empty frame are both carried in the fixed 12-byte first read; more contacts extend the frame. */
static inline int __attribute__((unused))
darwin_gt9886_parse_frame(const uint8_t *data, size_t length, uint16_t max_x, uint16_t max_y,
	struct darwin_gt9886_frame *frame)
{
	struct darwin_gt9886_frame decoded = { 0 };
	uint8_t sum = 0;
	unsigned count;
	size_t expected, checked;

	if (data == NULL || frame == NULL || length == 0 || max_x == 0 || max_y == 0) {
		return DARWIN_GT9886_BAD_FRAME;
	}
	if (!(data[0] & DARWIN_GT9886_READY)) {
		return data[0] & DARWIN_GT9886_REQUEST ? DARWIN_GT9886_UNSUPPORTED_REQUEST : DARWIN_GT9886_NO_REPORT;
	}
	if (length < DARWIN_GT9886_FIRST_BYTES) {
		return DARWIN_GT9886_BAD_FRAME;
	}
	count = data[1] & 0x0fu;
	if (count > DARWIN_GT9886_MAX_CONTACTS) {
		return DARWIN_GT9886_BAD_FRAME;
	}
	expected = count > 1 ? (size_t)count * DARWIN_GT9886_POINT_BYTES + 4 : DARWIN_GT9886_FIRST_BYTES;
	if (length != expected) {
		return DARWIN_GT9886_BAD_FRAME;
	}
	checked = (size_t)count * DARWIN_GT9886_POINT_BYTES + 4;
	for (size_t i = 0; i < checked; i++) {
		sum = (uint8_t)(sum + data[i]);
	}
	if (sum != 0) {
		return DARWIN_GT9886_BAD_FRAME;
	}
	for (unsigned i = 0; i < count; i++) {
		const uint8_t *point = data + 2 + i * DARWIN_GT9886_POINT_BYTES;
		unsigned id, x, y;
		uint16_t bit;

		/* Normandy pen records use a high-bit type and are not finger contacts. */
		if (point[0] & DARWIN_GT9886_PEN) {
			continue;
		}
		id = point[0] & 0x0fu;
		if (id >= DARWIN_GT9886_MAX_CONTACTS) {
			return DARWIN_GT9886_BAD_FRAME;
		}
		bit = (uint16_t)(1u << id);
		if (decoded.active & bit) {
			return DARWIN_GT9886_BAD_FRAME;
		}
		x = point[1] | ((unsigned)point[2] << 8);
		y = point[3] | ((unsigned)point[4] << 8);
		if (x > max_x || y > max_y) {
			return DARWIN_GT9886_BAD_FRAME;
		}
		decoded.active |= bit;
		decoded.x[id] = (uint16_t)x;
		decoded.y[id] = (uint16_t)y;
		decoded.width[id] = point[5];
	}
	*frame = decoded;       /* a malformed report never partially changes caller state */
	return DARWIN_GT9886_REPORT;
}

#endif /* _DARWIN_GT9886_REPORT_H */
