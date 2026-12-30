/* One ICNSS device. The HackiOS board owns resources and driver lifetime. */
#pragma once
#include <linux/device.h>
#include <linux/of.h>
#include <linux/ioport.h>

struct platform_device {
	struct device dev;
	const char *name;
	int id;
};

struct platform_driver {
	struct device_driver driver;
	int (*probe)(struct platform_device *device);
	void (*remove)(struct platform_device *device);
	void (*shutdown)(struct platform_device *device);
};

const void *device_get_match_data(const struct device *dev);
struct resource *platform_get_resource_byname(struct platform_device *dev, unsigned type, const char *name);
int platform_get_irq(struct platform_device *dev, unsigned index);
int platform_driver_register(struct platform_driver *driver);
void platform_driver_unregister(struct platform_driver *driver);
int of_reserved_mem_region_to_resource(const struct device_node *node, unsigned index, struct resource *region);
#define MEMREMAP_WT (1UL << 1)
void *devm_memremap(struct device *dev, unsigned long address, size_t size, unsigned long flags);

static inline int
device_property_read_u32(struct device *dev, const char *key, u32 *value)
{
	return of_property_read_u32(dev->of_node, key, value);
}

static inline void *
platform_get_drvdata(struct platform_device *dev)
{
	return dev_get_drvdata(&dev->dev);
}

static inline void
platform_set_drvdata(struct platform_device *dev, void *data)
{
	dev_set_drvdata(&dev->dev, data);
}

#define module_platform_driver(driver) \
	struct platform_driver *lx_snoc_driver(void) { return &(driver); }
