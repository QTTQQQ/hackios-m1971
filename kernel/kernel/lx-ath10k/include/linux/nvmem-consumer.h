#pragma once
#include <linux/err.h>

struct nvmem_cell;
struct device;

/* The SNOC board supplies no NVMEM cells. Let core.c try FirmwarePack. */
static inline struct nvmem_cell *
devm_nvmem_cell_get(struct device *dev, const char *name)
{
	return ERR_PTR(-ENOENT);
}

static inline void *
nvmem_cell_read(struct nvmem_cell *cell, size_t *length)
{
	return ERR_PTR(-ENODEV);
}
