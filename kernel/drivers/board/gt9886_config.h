/*
 * Goodix GT9886 (Normandy) configuration-container parsing.
 *
 * The group file layout and checksum rules follow Goodix's open-source cfg-bin reader and
 * M1971 Recovery's GT9886 Sensor-ID-1 diagnostics. The configuration bytes remain a caller-owned,
 * read-only view; this code does not embed or write vendor data.
 */
#ifndef _DARWIN_GT9886_CONFIG_H
#define _DARWIN_GT9886_CONFIG_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define DARWIN_GT9886_CFG_BIN_HEAD_BYTES  16u
#define DARWIN_GT9886_CFG_MAX_PACKAGES    32u
#define DARWIN_GT9886_CFG_MAX_BYTES       1024u
#define DARWIN_GT9886_CFG_MAX_BANKS       64u
#define DARWIN_GT9886_CFG_GLOBAL_CHECKSUM  4u
#define DARWIN_GT9886_CFG_VERSION_AT      5u
#define DARWIN_GT9886_CFG_PACKAGE_COUNT   9u
#define DARWIN_GT9886_CFG_OFFSETS_AT      DARWIN_GT9886_CFG_BIN_HEAD_BYTES
#define DARWIN_GT9886_CFG_IC_TYPE_BYTES   15u
#define DARWIN_GT9886_CFG_CONST_BYTES     56u
#define DARWIN_GT9886_CFG_REG_BYTES       65u
#define DARWIN_GT9886_CFG_PACKAGE_HEAD   (DARWIN_GT9886_CFG_CONST_BYTES + DARWIN_GT9886_CFG_REG_BYTES)
#define DARWIN_GT9886_CFG_TYPE_NORMAL     1u

enum darwin_gt9886_cfg_error {
	DARWIN_GT9886_CFG_OK = 0,
	DARWIN_GT9886_CFG_BAD_CONTAINER = -1,
	DARWIN_GT9886_CFG_NO_SENSOR_PACKAGE = -2,
	DARWIN_GT9886_CFG_BAD_CONFIG = -3,
};

struct darwin_gt9886_config {
	const uint8_t *data;
	size_t length;
	uint8_t version[4];
	uint8_t package_count;
	uint8_t sensor_id;
	uint8_t cfg_type;
	uint8_t version_length;
	uint8_t pid_length;
	uint8_t vid_length;
	uint8_t sensor_id_mask;
	uint16_t cfg_send_flag_reg;
	uint16_t version_reg;
	uint16_t pid_reg;
	uint16_t vid_reg;
	uint16_t sensor_reg;
	uint16_t cfg_reg;
	uint16_t command_reg;
	uint16_t coordinate_reg;
	char pid[9];
};

static inline uint16_t __attribute__((unused))
darwin_gt9886_cfg_le16(const uint8_t *p)
{
	return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}

static inline uint32_t __attribute__((unused))
darwin_gt9886_cfg_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Normandy's cfg head is four bytes: version, two reserved bytes, bank count; its byte sum is 0. */
static inline int __attribute__((unused))
darwin_gt9886_validate_config(const uint8_t *data, size_t length, uint8_t *bank_count)
{
	uint8_t sum = 0;
	unsigned banks;
	size_t at = 4;

	if (data == NULL || length < 4 || length > DARWIN_GT9886_CFG_MAX_BYTES) {
		return DARWIN_GT9886_CFG_BAD_CONFIG;
	}
	for (size_t i = 0; i < 4; i++) {
		sum = (uint8_t)(sum + data[i]);
	}
	if (sum != 0) {
		return DARWIN_GT9886_CFG_BAD_CONFIG;
	}
	banks = data[2];
	if (banks == 0 || banks > DARWIN_GT9886_CFG_MAX_BANKS) {
		return DARWIN_GT9886_CFG_BAD_CONFIG;
	}
	for (unsigned b = 0; b < banks; b++) {
		uint8_t bank_sum = 0;
		size_t bank_length;

		if (at > length || length - at < 2) {
			return DARWIN_GT9886_CFG_BAD_CONFIG;
		}
		/* Goodix bank: 2-byte bank header, declared value length, terminal checksum. */
		bank_length = (size_t)data[at + 1] + 3;
		if (bank_length < 3 || bank_length > length - at) {
			return DARWIN_GT9886_CFG_BAD_CONFIG;
		}
		for (size_t i = 0; i < bank_length; i++) {
			bank_sum = (uint8_t)(bank_sum + data[at + i]);
		}
		if (bank_sum != 0) {
			return DARWIN_GT9886_CFG_BAD_CONFIG;
		}
		at += bank_length;
	}
	if (bank_count != NULL) {
		*bank_count = (uint8_t)banks;
	}
	return DARWIN_GT9886_CFG_OK;
}

/* Select a Normandy package for SENSOR_ID and normal config type. The data view points into BIN. */
static inline int __attribute__((unused))
darwin_gt9886_select_config(const uint8_t *bin, size_t length, uint8_t sensor_id, struct darwin_gt9886_config *out)
{
	struct darwin_gt9886_config selected = { 0 };
	uint8_t checksum = 0, packages;
	size_t offsets_end;
	int found = 0;

	if (bin == NULL || out == NULL || length < DARWIN_GT9886_CFG_BIN_HEAD_BYTES ||
	    darwin_gt9886_cfg_le32(bin) != length) {
		return DARWIN_GT9886_CFG_BAD_CONTAINER;
	}
	packages = bin[DARWIN_GT9886_CFG_PACKAGE_COUNT];
	if (packages == 0 || packages > DARWIN_GT9886_CFG_MAX_PACKAGES) {
		return DARWIN_GT9886_CFG_BAD_CONTAINER;
	}
	offsets_end = DARWIN_GT9886_CFG_OFFSETS_AT + (size_t)packages * 2;
	if (offsets_end > length) {
		return DARWIN_GT9886_CFG_BAD_CONTAINER;
	}
	for (size_t i = DARWIN_GT9886_CFG_VERSION_AT; i < length; i++) {
		checksum = (uint8_t)(checksum + bin[i]);
	}
	if (checksum != bin[DARWIN_GT9886_CFG_GLOBAL_CHECKSUM]) {
		return DARWIN_GT9886_CFG_BAD_CONTAINER;
	}
	for (unsigned i = 0; i < packages; i++) {
		size_t offset = darwin_gt9886_cfg_le16(bin + DARWIN_GT9886_CFG_OFFSETS_AT + 2 * i);
		size_t end = i + 1 < packages ? darwin_gt9886_cfg_le16(bin + DARWIN_GT9886_CFG_OFFSETS_AT + 2 * (i + 1)) : length;
		size_t package_length, cfg_length;
		const uint8_t *pkg, *reg;
		uint32_t declared_length;
		uint8_t ic_type[DARWIN_GT9886_CFG_IC_TYPE_BYTES] = { 0 };

		if (offset < offsets_end || offset > length || end <= offset || end > length || end - offset < DARWIN_GT9886_CFG_PACKAGE_HEAD) {
			return DARWIN_GT9886_CFG_BAD_CONTAINER;
		}
		pkg = bin + offset;
		package_length = end - offset;
		declared_length = darwin_gt9886_cfg_le32(pkg);
		if (declared_length != package_length || package_length > UINT16_MAX + 0ULL) {
			return DARWIN_GT9886_CFG_BAD_CONTAINER;
		}
		memcpy(ic_type, pkg + 4, sizeof(ic_type));
		if (memcmp(ic_type, "normandy", sizeof("normandy") - 1) != 0 || ic_type[8] != 0) {
			continue;
		}
		if (pkg[19] != DARWIN_GT9886_CFG_TYPE_NORMAL || pkg[20] != sensor_id) {
			continue;
		}
		if (found) {
			return DARWIN_GT9886_CFG_NO_SENSOR_PACKAGE; /* ambiguous duplicate normal config */
		}
		cfg_length = package_length - DARWIN_GT9886_CFG_PACKAGE_HEAD;
		if (cfg_length == 0 || cfg_length > DARWIN_GT9886_CFG_MAX_BYTES) {
			return DARWIN_GT9886_CFG_BAD_CONTAINER;
		}
		reg = pkg + DARWIN_GT9886_CFG_CONST_BYTES;
		selected.data = pkg + DARWIN_GT9886_CFG_PACKAGE_HEAD;
		selected.length = cfg_length;
		selected.version_reg = darwin_gt9886_cfg_le16(reg + 4 * 1);
		selected.version_length = reg[4 * 1 + 2];
		selected.pid_reg = darwin_gt9886_cfg_le16(reg + 4 * 2);
		selected.pid_length = reg[4 * 2 + 2];
		selected.vid_reg = darwin_gt9886_cfg_le16(reg + 4 * 3);
		selected.vid_length = reg[4 * 3 + 2];
		selected.sensor_reg = darwin_gt9886_cfg_le16(reg + 4 * 4);
		selected.sensor_id_mask = reg[4 * 4 + 2];
		selected.cfg_send_flag_reg = darwin_gt9886_cfg_le16(reg + 4 * 0);
		selected.cfg_reg = darwin_gt9886_cfg_le16(reg + 4 * 7);
		selected.command_reg = darwin_gt9886_cfg_le16(reg + 4 * 9);
		selected.coordinate_reg = darwin_gt9886_cfg_le16(reg + 4 * 10);
		memcpy(selected.pid, pkg + 21, 8);
		selected.pid[8] = 0;
		selected.cfg_type = pkg[19];
		selected.sensor_id = pkg[20];
		if (selected.version_reg == 0 || selected.version_length == 0 || selected.version_length > 128 ||
		    selected.pid_reg == 0 || selected.pid_length == 0 || selected.pid_length > 8 || selected.vid_reg == 0 ||
		    selected.vid_length == 0 || selected.vid_length > 8 || selected.sensor_reg == 0 || selected.sensor_id_mask == 0 ||
		    selected.cfg_reg == 0 || selected.command_reg == 0 || selected.coordinate_reg == 0 ||
		    darwin_gt9886_validate_config(selected.data, selected.length, NULL) != DARWIN_GT9886_CFG_OK) {
			return DARWIN_GT9886_CFG_BAD_CONFIG;
		}
		found = 1;
	}
	if (!found) {
		return DARWIN_GT9886_CFG_NO_SENSOR_PACKAGE;
	}
	selected.package_count = packages;
	selected.version[0] = bin[DARWIN_GT9886_CFG_VERSION_AT];
	selected.version[1] = bin[DARWIN_GT9886_CFG_VERSION_AT + 1];
	selected.version[2] = bin[DARWIN_GT9886_CFG_VERSION_AT + 2];
	selected.version[3] = bin[DARWIN_GT9886_CFG_VERSION_AT + 3];
	*out = selected;
	return DARWIN_GT9886_CFG_OK;
}

#endif /* _DARWIN_GT9886_CONFIG_H */
