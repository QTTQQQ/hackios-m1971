#pragma once
#include <linux/err.h>
struct device;
struct pwrseq_desc;

/* Select upstream's direct-regulator binding on M1971. */
static inline struct pwrseq_desc *
devm_pwrseq_get(struct device *dev, const char *name)
{
	return ERR_PTR(-EPROBE_DEFER);
}

static inline int
pwrseq_power_on(struct pwrseq_desc *seq)
{
	return seq ? -EOPNOTSUPP : 0;
}

static inline int
pwrseq_power_off(struct pwrseq_desc *seq)
{
	return seq ? -EOPNOTSUPP : 0;
}
