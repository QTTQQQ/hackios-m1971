#pragma once
#include <linux/types.h>

/* Linux qcom_scm.h identifiers used by ath10k's two WLFW memory regions. */
enum {
	QCOM_SCM_VMID_HLOS = 3,
	QCOM_SCM_VMID_MSS_MSA = 15,
	QCOM_SCM_VMID_WLAN = 0x18,
	QCOM_SCM_VMID_WLAN_CE = 0x19,
	QCOM_SCM_PERM_RW = 0x06,
};

struct qcom_scm_vmperm {
	u32 vmid;
	u32 perm;
};

int qcom_scm_assign_mem(phys_addr_t address, size_t length, u64 *owners,
    const struct qcom_scm_vmperm *permissions, unsigned count);
