#pragma once
#include_next <linux/of.h>

/* This synthetic node exposes no DT calibration bytes or FEM names.
 * ath10k obtains its calibration from the phone's board file. */
static inline int
of_property_read_u8_array(const struct device_node *node, const char *key, u8 *bytes, size_t count)
{
	int length;
	const void *value = of_get_property(node, key, &length);

	if (!value)
		return -EINVAL;
	if (length < 0 || count > (size_t)length)
		return -EOVERFLOW;
	memcpy(bytes, value, count);
	return 0;
}

static inline int
of_property_read_u8(const struct device_node *node, const char *key, u8 *byte)
{
	return of_property_read_u8_array(node, key, byte, 1);
}

static inline int
of_property_read_string_index(const struct device_node *node, const char *key, int index, const char **value)
{
	return index == 0 ? of_property_read_string(node, key, value) : -ENODATA;
}
