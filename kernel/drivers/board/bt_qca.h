/*
 * Bluetooth: the firmware a Qualcomm controller is given before it is used -- its patch to the ROM ("rampatch") and
 * its configuration (NVM) -- as the files the phone's Android has (vendor/firmware: msbtfw*.mbn or .tlv, msnv*.bin)
 * and as the commands that carry them. Pure: no hardware, no locks; board/bt_uart.c sends what is made here and
 * hands back what the controller answers, and a test runs these on a host (workbench/bt_qca_test.c).
 *
 * What the files are and how they are sent is Qualcomm's protocol as Linux's drivers/bluetooth/btqca.c speaks it
 * (written here from what that driver does, not from its code):
 *   - a TLV file: one header word, its type in the low byte (1 the patch, 2 the NVM) and the length of what follows in
 *     the three above; a patch's own header then says, among the rest, its "download mode": which answers the
 *     controller leaves out while the segments come;
 *   - an ELF file (.mbn, the newer chips' patch): sent as it is, every segment answered;
 *   - either goes in segments of at most 243 bytes, each the vendor command 0xfc00 with the sub-command 0x1e (TLV
 *     request), the segment's length, and the segment; WCN3990 answers with vendor event response type 0x04, while
 *     newer controllers answer with Command Complete response type 0x1e. The download mode can omit those answers for
 *     intermediate segments. The last segment is answered whatever the mode says.
 *
 * The NVM is sent as it is: Linux changes two of its tags to turn on the controller's in-band sleep and a faster UART,
 * which board/bt_uart.c, at 115200 baud without that sleep protocol, does not want.
 */
#ifndef BOARD_BT_QCA_H
#define BOARD_BT_QCA_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define BT_QCA_SEGMENT          243u    /* the most a segment carries */
#define BT_QCA_TLV_REQUEST      0x1e    /* the sub-command of 0xfc00 that carries a segment */
#define BT_QCA_OPCODE           0xfc00u /* EDL: Qualcomm's vendor command */
#define BT_QCA_BAUD_OPCODE      0xfc48u /* change the controller UART speed */
#define BT_QCA_BAUD_115200      0       /* values in btqca.h's enum qca_baudrate */
#define BT_QCA_BAUD_3200000     17
#define BT_QCA_COMMAND_MOST     (4 + 2 + BT_QCA_SEGMENT)        /* a segment's H4 command, whole */

enum bt_qca_kind {
	BT_QCA_NOT_ONE = 0,             /* a file that is none of these, or one that says it is longer than it is */
	BT_QCA_PATCH,                   /* a TLV patch (type 1) */
	BT_QCA_NVM,                     /* a TLV configuration (type 2) */
	BT_QCA_ELF,                     /* an ELF patch (.mbn) */
};

/* Which answers the controller leaves out while a patch's segments come (a TLV patch's download mode) */
#define BT_QCA_ANSWERS_ALL      0       /* none: each segment is answered */
#define BT_QCA_NO_VENDOR_EVENT  1       /* no vendor event */
#define BT_QCA_NO_COMPLETE      2       /* no Command Complete */
#define BT_QCA_NO_EITHER        3       /* neither */

struct bt_qca_file {
	enum bt_qca_kind kind;
	uint8_t mode;                   /* BT_QCA_ANSWERS_ALL ... BT_QCA_NO_EITHER (a TLV patch's; ANSWERS_ALL otherwise) */
	uint16_t product, rom_build, patch_version;     /* a TLV patch's header says them; 0 otherwise */
};

static inline uint32_t
bt_qca_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/*
 * What DATA, SIZE bytes long, is: a TLV patch or configuration whose header's length is what follows it, or an ELF file
 * of at least its identification. A TLV patch's header (after the word: total size, data length, format version,
 * signature, download mode, reserved, product, ROM build, patch version) is read for the download mode and the
 * versions, which are said in the log.
 */
static inline struct bt_qca_file
bt_qca_identify(const uint8_t *data, uint32_t size)
{
	struct bt_qca_file f = { BT_QCA_NOT_ONE, BT_QCA_ANSWERS_ALL, 0, 0, 0 };
	uint32_t word, length;

	if (data == NULL) {
		return f;
	}
	if (size >= 16 && data[0] == 0x7f && data[1] == 'E' && data[2] == 'L' && data[3] == 'F') {
		f.kind = BT_QCA_ELF;
		return f;
	}
	if (size < 4) {
		return f;
	}
	word = bt_qca_le32(data);
	length = word >> 8;
	if (length == 0 || length > size - 4) {
		return f;
	}
	switch (word & 0xff) {
	case 1:
		if (length < 22) {
			return f;       /* (no room for the patch's own header) */
		}
		f.kind = BT_QCA_PATCH;
		f.mode = data[4 + 10] <= BT_QCA_NO_EITHER ? data[4 + 10] : BT_QCA_ANSWERS_ALL;
		f.product = (uint16_t)(data[4 + 12] | data[4 + 13] << 8);
		f.rom_build = (uint16_t)(data[4 + 14] | data[4 + 15] << 8);
		f.patch_version = (uint16_t)(data[4 + 16] | data[4 + 17] << 8);
		return f;
	case 4: /* a WCN3990 configuration: Bluetooth TLV followed by an FM TLV */
		if (length < 4 || data[4] != 2 || (bt_qca_le32(data + 4) >> 8) > length - 4) {
			return f;
		}
		/* FALLTHROUGH */
	case 2:
		f.kind = BT_QCA_NVM;
		return f;
	default:
		return f;
	}
}

/*
 * Cherokee controller versions use the firmware suffix in their Qualcomm
 * patch table. The EDL_PATCH_GETVER build value is not always the patch
 * header's ROM build (for example, 0x1001 selects 21 with header build
 * 0x0201).
 */
struct bt_qca_cherokee_version {
	uint8_t file_digits;
	uint16_t rom_build;
};

static inline bool
bt_qca_cherokee_version(uint32_t soc_id, uint16_t product, uint16_t rom,
    struct bt_qca_cherokee_version *version)
{
	static const struct {
		uint32_t soc_id;
		uint16_t product, rom;
		uint8_t file_digits;
		uint16_t rom_build;
	} known[] = {
		{ 0x40010200, 0x000a, 0x0200, 0x20, 0x0200 },
		{ 0x40010201, 0x000a, 0x0200, 0x20, 0x0200 },
		{ 0x40010214, 0x000a, 0x0201, 0x21, 0x0201 },
		{ 0x40010224, 0x000a, 0x1001, 0x21, 0x0201 },
		{ 0x40010310, 0x000a, 0x0300, 0x30, 0x0300 },
		{ 0x40010320, 0x000a, 0x0302, 0x32, 0x0302 },
		{ 0x40014320, 0x000a, 0x0302, 0x32, 0x0302 },
	};

	for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
		if (known[i].soc_id == soc_id && known[i].product == product && known[i].rom == rom) {
			version->file_digits = known[i].file_digits;
			version->rom_build = known[i].rom_build;
			return true;
		}
	}
	return false;
}

/* The WCN3990 HCI baud byte is at offset 2, unlike the WCN6750. Validate
 * every extent before changing the RAM copy. Leave the FM section untouched.
 * SPEED is the enum qca_baudrate value for the host UART. When ADDRESS is supplied,
 * keep NVM tag 2 in step with Darwin's /chosen MAC. */
static inline bool
bt_qca_wcn3990_nvm(uint8_t *data, uint32_t size, const uint8_t *address, uint8_t speed)
{
	if (size < 8 || data[0] != 4 || data[4] != 2 || (bt_qca_le32(data) >> 8) != size - 4) {
		return false;
	}
	uint32_t end = 8 + (bt_qca_le32(data + 4) >> 8);
	if (end > size || (end < size && (size - end < 4 || data[end] != 3 ||
	    (bt_qca_le32(data + end) >> 8) != size - end - 4))) {
		return false;
	}
	uint8_t *address_tag = NULL, *hci = NULL, *sleep = NULL;
	for (uint32_t at = 8; at < end;) {
		if (end - at < 12) {
			return false;
		}
		uint32_t header = bt_qca_le32(data + at);
		uint16_t tag = (uint16_t)header, length = header >> 16;
		at += 12;
		if (length > end - at) {
			return false;
		}
		if (tag == 2) {
			if (address_tag || length != 6) return false;
			address_tag = data + at;
		} else if (tag == 17) {
			if (hci || length < 3) return false;
			hci = data + at;
		} else if (tag == 27) {
			if (sleep || length < 1) return false;
			sleep = data + at;
		}
		at += length;
	}
	if (!hci || !sleep || (address != NULL && address_tag == NULL)) return false;
	if (address != NULL) {
		for (unsigned i = 0; i < 6; i++) {
			address_tag[i] = address[5 - i];
		}
	}
	hci[0] &= ~0x80;   /* no in-band sleep */
	hci[2] = speed;
	sleep[0] &= ~1;   /* no deep sleep */
	return true;
}

/* How many segments a file of SIZE bytes goes in */
static inline uint32_t
bt_qca_segments(uint32_t size)
{
	return (size + BT_QCA_SEGMENT - 1) / BT_QCA_SEGMENT;
}

/*
 * The H4 command that carries segment NUMBER of DATA (SIZE bytes), into COMMAND (ROOM bytes): its length, 0 when there
 * is no such segment or no room for it.
 */
static inline unsigned
bt_qca_segment(uint8_t *command, unsigned room, const uint8_t *data, uint32_t size, uint32_t number)
{
	uint32_t at = number * BT_QCA_SEGMENT, length;

	if (number >= bt_qca_segments(size)) {
		return 0;
	}
	length = size - at < BT_QCA_SEGMENT ? size - at : BT_QCA_SEGMENT;
	if (room < 6 + length) {
		return 0;
	}
	command[0] = 1;                                 /* H4: a command */
	command[1] = (uint8_t)BT_QCA_OPCODE;
	command[2] = (uint8_t)(BT_QCA_OPCODE >> 8);
	command[3] = (uint8_t)(2 + length);
	command[4] = BT_QCA_TLV_REQUEST;
	command[5] = (uint8_t)length;
	memcpy(command + 6, data + at, length);
	return 6 + length;
}

/* Is segment NUMBER of a file of SIZE bytes answered, in MODE? (the last always is) */
static inline bool
bt_qca_answered(uint8_t mode, uint32_t size, uint32_t number)
{
	return mode == BT_QCA_ANSWERS_ALL || mode == BT_QCA_NO_COMPLETE || number + 1 >= bt_qca_segments(size);
}

/*
 * What the controller's EVENT (an H4 packet of N bytes) says of a segment: 1 taken, -1 refused (its status), 0 not an
 * answer to a segment at all (another event, which the caller passes over).
 */
static inline int
bt_qca_segment_answer(const uint8_t *event, unsigned n)
{
	if (n >= 6 && event[0] == 4 && event[1] == 0xff && event[2] >= 3 && 3u + event[2] <= n &&
	    event[3] == 0x00 && (event[4] == 0x04 || event[4] == BT_QCA_TLV_REQUEST)) {
		/* WCN3990 reports EDL_TLV_DNLD_RES_EVT (0x04), not the sent TLV request (0x1e). */
		return event[5] == 0 ? 1 : -1;
	}
	if (n >= 7 && event[0] == 4 && event[1] == 0x0e && event[2] >= 4 && event[4] == (uint8_t)BT_QCA_OPCODE &&
	    event[5] == (uint8_t)(BT_QCA_OPCODE >> 8)) {
		/* a Command Complete of 0xfc00: its status, then (as Linux's btqca reads it) the request it answers -- one of
		 * another request (the version's, 0x19) is not a segment's, nor taken for one */
		if (event[2] >= 5 && n >= 8 && event[7] != BT_QCA_TLV_REQUEST) {
			return 0;
		}
		return event[6] == 0 ? 1 : -1;
	}
	return 0;
}

#endif /* BOARD_BT_QCA_H */
