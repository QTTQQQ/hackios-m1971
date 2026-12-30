#pragma once
#include <linux/notifier.h>

enum qcom_ssr_event {
	QCOM_SSR_BEFORE_POWERUP,
	QCOM_SSR_AFTER_POWERUP,
	QCOM_SSR_BEFORE_SHUTDOWN,
	QCOM_SSR_AFTER_SHUTDOWN,
};

struct qcom_ssr_notify_data {
	const char *name;
	bool crashed;
};

void *qcom_register_ssr_notifier(const char *name, struct notifier_block *notifier);
int qcom_unregister_ssr_notifier(void *handle, struct notifier_block *notifier);
