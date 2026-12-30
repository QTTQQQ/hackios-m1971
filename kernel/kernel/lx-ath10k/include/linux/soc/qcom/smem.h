#pragma once
#include <linux/types.h>

#define QCOM_SMEM_HOST_ANY (~0U)
void *qcom_smem_get(unsigned host, unsigned item, size_t *length);
