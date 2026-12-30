/* SPDX-License-Identifier: ISC */
/*
 * Wi-Fi radio WCN3990 on Qualcomm's ICNSS / SNOC bus (drivers/board/wifi_wcn3990.c).
 *
 * On SM8150 the Wi-Fi DSP image (wlanmdsp.mbn) runs as a protection domain inside the MPSS
 * (board/mpss.c), and its control service WLFW (QMI service 0x45, version 1, instance 0) is
 * served on the MPSS's QRTR router (darwin_mpss_qrtr()). This driver speaks the ath10k WLFW
 * protocol from upstream Linux (drivers/net/wireless/ath/ath10k/qmi.c, qmi_wlfw_v01.h) on that
 * router, then brings up the ICNSS copy engines on the radio's registers.
 *
 * Where the radio, its firmware region (MSA) and its supplies are is the board's wifi-snoc { }
 * (board/board.h), never constants of one phone in the driver.
 *
 * Boot-arg wcn3990=N:
 *   -1   a look, reading only: the board's wifi-snoc { } values, the RPMh addresses from the
 *        SoC's command database, and whether the MPSS's QRTR is up. No register is written,
 *        no supply is voted, nothing is mapped beyond the command database's read mapping.
 *   1    WLFW protocol handshake on the MPSS's QRTR: IND_REGISTER, HOST_CAP, MSA_INFO (the
 *        firmware's memory regions are assigned through TrustZone SCM_MP_ASSIGN with four SMC
 *        arguments), MSA_READY, CAP. Nothing of the radio's registers is touched until BDF:
 *        with wcn3990_bdf=1 the radio is powered (RPMh supplies, WLAN_EN GPIO, RF clock, QDSS
 *        clock), DYNAMIC_FEATURE_MASK is sent, and the board's board data file (from the
 *        loader's FirmwarePack, wcn3990_bdf_file=NAME, default bdwlan.bin) is sent with
 *        BDF_DOWNLOAD (0x25) and CAL_REPORT (0x26), then FW_READY (0x21) is watched. A firmware
 *        REJUVENATE (0x39) is answered with REJUVENATE_ACK (0x3a), and a WLFW service restart
 *        on a new QRTR port is followed by reconnecting and repeating the handshake once.
 *
 * Boot arguments:
 *   wcn3990_bdf=1           after CAP send BDF_DOWNLOAD from the FirmwarePack and CAL_REPORT
 *   wcn3990_bdf_file=NAME   board data file in FirmwarePack (default bdwlan.bin, else the board_id match)
 *   wcn3990_assign_msa=0    skip granting MSA regions to the firmware's VMIDs via TrustZone SCM_MP_ASSIGN (default: done)
 *   wcn3990_power=0         do not vote the radio's RPMh supplies and QDSS clock before BDF (default: voted)
 *   wcn3990_dyn_mask=0      skip WLFW DYNAMIC_FEATURE_MASK (0x3b, mask 0x1000000) before BDF
 *   wcn3990_board_client=1  send BDF/CAL on a second QMI client (client_id "NOMD") as on raphael/vayu
 *   wcn3990_cal_legacy=1    include the optional 0x11 field in CAL_REPORT
 *   wcn3990=2               start SNOC ath10k, optionally scan, then offer the station to Darwin
 *   wifi=1                  use this board’s radio with the Darwin network service
 *   wcn3990_smmu=0          do not set up the radio's SMMU stream context before MSA (default: not touched at level 1)
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <sys/board/input.h>
#include <sys/board/qmi.h>
#include <sys/board/qrtr.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <vm/memory_types.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>

#include "kernel.h"
#include "board.h"
#include "mmio.h"
#include "cache.h"
#include "log.h"
#include "time.h"
#include "cmd_db.h"
#include "rpmh.h"
#include "smmu.h"
#include "scm.h"

#define WLFW_SERVICE                0x45
#define WLFW_IND_REGISTER_REQ       0x0020
#define WLFW_FW_READY_IND           0x0021
#define WLFW_WLAN_MODE_REQ          0x0022
#define WLFW_HOST_CAP_REQ           0x0034
#define WLFW_CAP_REQ                0x0024
#define WLFW_MSA_INFO_REQ           0x002d
#define WLFW_MSA_READY_REQ          0x002e
#define WLFW_MSA_READY_IND          0x002b
#define WLFW_BDF_DOWNLOAD_REQ       0x0025
#define WLFW_CAL_REPORT_REQ         0x0026
#define WLFW_FW_INIT_DONE_IND       0x0038
#define WLFW_REJUVENATE_IND         0x0039
#define WLFW_REJUVENATE_ACK_REQ     0x003a
#define WLFW_DYN_FEATURE_MASK_REQ   0x003b
#define WLFW_CLIENT_ID              0x4b4e454c
#define WLFW_BOARD_CLIENT_ID        0x444d4f4e
#define WLFW_MAX_DATA_SIZE          6144
#define WLFW_MAX_MEM_REG            2

struct wlfw_mem_region {
	uint64_t region_addr;
	uint32_t size;
	uint8_t secure_flag;
};

struct wlfw_ind_req {
	uint8_t fw_ready_enable_valid, fw_ready_enable;
	uint8_t msa_ready_enable_valid, msa_ready_enable;
	uint8_t pin_connect_result_enable_valid, pin_connect_result_enable;
	uint8_t client_id_valid;
	uint32_t client_id;
	uint8_t fw_init_done_enable_valid, fw_init_done_enable;
};

struct wlfw_ind_resp {
	struct qmi_response_type_v01 resp;
	uint8_t fw_status_valid;
	uint64_t fw_status;
};

struct wlfw_host_cap_req {
	uint8_t daemon_support_valid;
	uint32_t daemon_support;
	uint8_t bdf_support_valid, bdf_support;
	uint8_t bdf_cache_support_valid, bdf_cache_support;
};

struct wlfw_host_cap_resp {
	struct qmi_response_type_v01 resp;
};

struct wlfw_msa_info_req {
	uint64_t msa_addr;
	uint32_t size;
};

struct wlfw_msa_info_resp {
	struct qmi_response_type_v01 resp;
	uint32_t mem_region_info_len;
	struct wlfw_mem_region mem_region_info[WLFW_MAX_MEM_REG];
};

struct wlfw_msa_ready_resp {
	struct qmi_response_type_v01 resp;
};

struct wlfw_chip_info {
	uint32_t chip_id, chip_family;
};

struct wlfw_board_info {
	uint32_t board_id;
};

struct wlfw_soc_info {
	uint32_t soc_id;
};

struct wlfw_fw_version {
	uint32_t fw_version;
	char fw_build_timestamp[33];
};

struct wlfw_cap_resp {
	struct qmi_response_type_v01 resp;
	uint8_t chip_info_valid;
	struct wlfw_chip_info chip_info;
	uint8_t board_info_valid;
	struct wlfw_board_info board_info;
	uint8_t soc_info_valid;
	struct wlfw_soc_info soc_info;
	uint8_t fw_version_info_valid;
	struct wlfw_fw_version fw_version_info;
	uint8_t fw_build_id_valid;
	char fw_build_id[129];
	uint8_t num_macs_valid, num_macs;
};

struct wlfw_bdf_req {
	uint8_t valid;
	uint8_t file_id_valid;
	int32_t file_id;
	uint8_t total_size_valid;
	uint32_t total_size;
	uint8_t seg_id_valid;
	uint32_t seg_id;
	uint8_t data_valid;
	uint32_t data_len;
	uint8_t data[WLFW_MAX_DATA_SIZE];
	uint8_t end_valid, end;
	uint8_t bdf_type_valid, bdf_type;
};

struct wlfw_resp_only {
	struct qmi_response_type_v01 resp;
};

struct wlfw_cal_report_req {
	uint32_t meta_data_len;
	uint32_t meta_data[5];
	uint8_t tlv11_valid, tlv11;
};

struct wlfw_dyn_mask_req {
	uint8_t mask_valid;
	uint64_t mask;
};

struct wlfw_rejuv_req {
	uint8_t cause_valid, cause;
	uint8_t subsys_valid, subsys;
	uint8_t line_valid;
	uint16_t line;
	uint8_t fn_valid;
	char fn[64];
};

#define EI_FLAG(st, field, tlv) { .data_type = QMI_OPT_FLAG, .elem_len = 1, .elem_size = 1, .array_type = NO_ARRAY, .tlv_type = (tlv), .offset = offsetof(struct st, field) }
#define EI_U8(st, field, tlv) { .data_type = QMI_UNSIGNED_1_BYTE, .elem_len = 1, .elem_size = 1, .array_type = NO_ARRAY, .tlv_type = (tlv), .offset = offsetof(struct st, field) }
#define EI_U16(st, field, tlv) { .data_type = QMI_UNSIGNED_2_BYTE, .elem_len = 1, .elem_size = 2, .array_type = NO_ARRAY, .tlv_type = (tlv), .offset = offsetof(struct st, field) }
#define EI_U32(st, field, tlv) { .data_type = QMI_UNSIGNED_4_BYTE, .elem_len = 1, .elem_size = 4, .array_type = NO_ARRAY, .tlv_type = (tlv), .offset = offsetof(struct st, field) }
#define EI_U64(st, field, tlv) { .data_type = QMI_UNSIGNED_8_BYTE, .elem_len = 1, .elem_size = 8, .array_type = NO_ARRAY, .tlv_type = (tlv), .offset = offsetof(struct st, field) }
#define EI_RESP(st, field) { .data_type = QMI_STRUCT, .elem_len = 1, .elem_size = sizeof(struct qmi_response_type_v01), .array_type = NO_ARRAY, .tlv_type = 0x02, .offset = offsetof(struct st, field), .ei_array = qmi_response_type_v01_ei }

static const struct qmi_elem_info region_ei[] = {
	{ .data_type = QMI_UNSIGNED_8_BYTE, .elem_len = 1, .elem_size = 8, .array_type = NO_ARRAY, .tlv_type = 0, .offset = offsetof(struct wlfw_mem_region, region_addr) },
	{ .data_type = QMI_UNSIGNED_4_BYTE, .elem_len = 1, .elem_size = 4, .array_type = NO_ARRAY, .tlv_type = 0, .offset = offsetof(struct wlfw_mem_region, size) },
	{ .data_type = QMI_UNSIGNED_1_BYTE, .elem_len = 1, .elem_size = 1, .array_type = NO_ARRAY, .tlv_type = 0, .offset = offsetof(struct wlfw_mem_region, secure_flag) },
	{ .data_type = QMI_EOTI }
};

static const struct qmi_elem_info ind_req_ei[] = {
	EI_FLAG(wlfw_ind_req, fw_ready_enable_valid, 0x10), EI_U8(wlfw_ind_req, fw_ready_enable, 0x10),
	EI_FLAG(wlfw_ind_req, msa_ready_enable_valid, 0x13), EI_U8(wlfw_ind_req, msa_ready_enable, 0x13),
	EI_FLAG(wlfw_ind_req, pin_connect_result_enable_valid, 0x14), EI_U8(wlfw_ind_req, pin_connect_result_enable, 0x14),
	EI_FLAG(wlfw_ind_req, client_id_valid, 0x15), EI_U32(wlfw_ind_req, client_id, 0x15),
	EI_FLAG(wlfw_ind_req, fw_init_done_enable_valid, 0x18), EI_U8(wlfw_ind_req, fw_init_done_enable, 0x18),
	{ .data_type = QMI_EOTI }
};

static const struct qmi_elem_info ind_resp_ei[] = {
	EI_RESP(wlfw_ind_resp, resp),
	EI_FLAG(wlfw_ind_resp, fw_status_valid, 0x10), EI_U64(wlfw_ind_resp, fw_status, 0x10),
	{ .data_type = QMI_EOTI }
};

static const struct qmi_elem_info host_cap_req_ei[] = {
	EI_FLAG(wlfw_host_cap_req, daemon_support_valid, 0x10), EI_U32(wlfw_host_cap_req, daemon_support, 0x10),
	EI_FLAG(wlfw_host_cap_req, bdf_support_valid, 0x14), EI_U8(wlfw_host_cap_req, bdf_support, 0x14),
	EI_FLAG(wlfw_host_cap_req, bdf_cache_support_valid, 0x15), EI_U8(wlfw_host_cap_req, bdf_cache_support, 0x15),
	{ .data_type = QMI_EOTI }
};

static const struct qmi_elem_info resp_only_ei[] = {
	EI_RESP(wlfw_resp_only, resp),
	{ .data_type = QMI_EOTI }
};

static const struct qmi_elem_info msa_info_req_ei[] = {
	EI_U64(wlfw_msa_info_req, msa_addr, 0x01), EI_U32(wlfw_msa_info_req, size, 0x02),
	{ .data_type = QMI_EOTI }
};

static const struct qmi_elem_info msa_info_resp_ei[] = {
	EI_RESP(wlfw_msa_info_resp, resp),
	{ .data_type = QMI_DATA_LEN, .elem_len = 1, .elem_size = 1, .array_type = NO_ARRAY, .tlv_type = 0x03, .offset = offsetof(struct wlfw_msa_info_resp, mem_region_info_len) },
	{ .data_type = QMI_STRUCT, .elem_len = WLFW_MAX_MEM_REG, .elem_size = sizeof(struct wlfw_mem_region), .array_type = VAR_LEN_ARRAY, .tlv_type = 0x03, .offset = offsetof(struct wlfw_msa_info_resp, mem_region_info), .ei_array = region_ei },
	{ .data_type = QMI_EOTI }
};

static const struct qmi_elem_info empty_req_ei[] = { { .data_type = QMI_EOTI } };

static const struct qmi_elem_info chip_info_ei[] = {
	{ .data_type = QMI_UNSIGNED_4_BYTE, .elem_len = 1, .elem_size = 4, .array_type = NO_ARRAY, .tlv_type = 0, .offset = 0 },
	{ .data_type = QMI_UNSIGNED_4_BYTE, .elem_len = 1, .elem_size = 4, .array_type = NO_ARRAY, .tlv_type = 0, .offset = 4 },
	{ .data_type = QMI_EOTI }
};
static const struct qmi_elem_info u32_sub_ei[] = {
	{ .data_type = QMI_UNSIGNED_4_BYTE, .elem_len = 1, .elem_size = 4, .array_type = NO_ARRAY, .tlv_type = 0, .offset = 0 },
	{ .data_type = QMI_EOTI }
};
static const struct qmi_elem_info fw_version_ei[] = {
	{ .data_type = QMI_UNSIGNED_4_BYTE, .elem_len = 1, .elem_size = 4, .array_type = NO_ARRAY, .tlv_type = 0, .offset = 0 },
	{ .data_type = QMI_STRING, .elem_len = 33, .elem_size = 1, .array_type = NO_ARRAY, .tlv_type = 0, .offset = 4 },
	{ .data_type = QMI_EOTI }
};

static const struct qmi_elem_info cap_resp_ei[] = {
	EI_RESP(wlfw_cap_resp, resp),
	EI_FLAG(wlfw_cap_resp, chip_info_valid, 0x10),
	{ .data_type = QMI_STRUCT, .elem_len = 1, .elem_size = sizeof(struct wlfw_chip_info), .array_type = NO_ARRAY, .tlv_type = 0x10, .offset = offsetof(struct wlfw_cap_resp, chip_info), .ei_array = chip_info_ei },
	EI_FLAG(wlfw_cap_resp, board_info_valid, 0x11),
	{ .data_type = QMI_STRUCT, .elem_len = 1, .elem_size = sizeof(struct wlfw_board_info), .array_type = NO_ARRAY, .tlv_type = 0x11, .offset = offsetof(struct wlfw_cap_resp, board_info), .ei_array = u32_sub_ei },
	EI_FLAG(wlfw_cap_resp, soc_info_valid, 0x12),
	{ .data_type = QMI_STRUCT, .elem_len = 1, .elem_size = sizeof(struct wlfw_soc_info), .array_type = NO_ARRAY, .tlv_type = 0x12, .offset = offsetof(struct wlfw_cap_resp, soc_info), .ei_array = u32_sub_ei },
	EI_FLAG(wlfw_cap_resp, fw_version_info_valid, 0x13),
	{ .data_type = QMI_STRUCT, .elem_len = 1, .elem_size = sizeof(struct wlfw_fw_version), .array_type = NO_ARRAY, .tlv_type = 0x13, .offset = offsetof(struct wlfw_cap_resp, fw_version_info), .ei_array = fw_version_ei },
	EI_FLAG(wlfw_cap_resp, fw_build_id_valid, 0x14),
	{ .data_type = QMI_STRING, .elem_len = 129, .elem_size = 1, .array_type = NO_ARRAY, .tlv_type = 0x14, .offset = offsetof(struct wlfw_cap_resp, fw_build_id) },
	EI_FLAG(wlfw_cap_resp, num_macs_valid, 0x15), EI_U8(wlfw_cap_resp, num_macs, 0x15),
	{ .data_type = QMI_EOTI }
};

static const struct qmi_elem_info bdf_req_ei[] = {
	EI_U8(wlfw_bdf_req, valid, 0x01),
	EI_FLAG(wlfw_bdf_req, file_id_valid, 0x10),
	{ .data_type = QMI_SIGNED_4_BYTE_ENUM, .elem_len = 1, .elem_size = 4, .array_type = NO_ARRAY, .tlv_type = 0x10, .offset = offsetof(struct wlfw_bdf_req, file_id) },
	EI_FLAG(wlfw_bdf_req, total_size_valid, 0x11), EI_U32(wlfw_bdf_req, total_size, 0x11),
	EI_FLAG(wlfw_bdf_req, seg_id_valid, 0x12), EI_U32(wlfw_bdf_req, seg_id, 0x12),
	EI_FLAG(wlfw_bdf_req, data_valid, 0x13),
	{ .data_type = QMI_DATA_LEN, .elem_len = 1, .elem_size = 2, .array_type = NO_ARRAY, .tlv_type = 0x13, .offset = offsetof(struct wlfw_bdf_req, data_len) },
	{ .data_type = QMI_UNSIGNED_1_BYTE, .elem_len = WLFW_MAX_DATA_SIZE, .elem_size = 1, .array_type = VAR_LEN_ARRAY, .tlv_type = 0x13, .offset = offsetof(struct wlfw_bdf_req, data) },
	EI_FLAG(wlfw_bdf_req, end_valid, 0x14), EI_U8(wlfw_bdf_req, end, 0x14),
	EI_FLAG(wlfw_bdf_req, bdf_type_valid, 0x15), EI_U8(wlfw_bdf_req, bdf_type, 0x15),
	{ .data_type = QMI_EOTI }
};

static const struct qmi_elem_info cal_req_ei[] = {
	{ .data_type = QMI_DATA_LEN, .elem_len = 5, .elem_size = 1, .array_type = NO_ARRAY, .tlv_type = 0x01, .offset = offsetof(struct wlfw_cal_report_req, meta_data_len) },
	{ .data_type = QMI_SIGNED_4_BYTE_ENUM, .elem_len = 5, .elem_size = 4, .array_type = VAR_LEN_ARRAY, .tlv_type = 0x01, .offset = offsetof(struct wlfw_cal_report_req, meta_data) },
	EI_FLAG(wlfw_cal_report_req, tlv11_valid, 0x11), EI_U8(wlfw_cal_report_req, tlv11, 0x11),
	{ .data_type = QMI_EOTI }
};

static const struct qmi_elem_info dyn_mask_req_ei[] = {
	EI_FLAG(wlfw_dyn_mask_req, mask_valid, 0x10), EI_U64(wlfw_dyn_mask_req, mask, 0x10),
	{ .data_type = QMI_EOTI }
};

static const struct qmi_elem_info rejuv_ind_ei[] = {
	EI_FLAG(wlfw_rejuv_req, cause_valid, 0x10), EI_U8(wlfw_rejuv_req, cause, 0x10),
	EI_FLAG(wlfw_rejuv_req, subsys_valid, 0x11), EI_U8(wlfw_rejuv_req, subsys, 0x11),
	EI_FLAG(wlfw_rejuv_req, line_valid, 0x12), EI_U16(wlfw_rejuv_req, line, 0x12),
	EI_FLAG(wlfw_rejuv_req, fn_valid, 0x13),
	{ .data_type = QMI_STRING, .elem_len = 64, .elem_size = 1, .array_type = NO_ARRAY, .tlv_type = 0x13, .offset = offsetof(struct wlfw_rejuv_req, fn) },
	{ .data_type = QMI_EOTI }
};

static volatile bool leaving, stopping;
static bool worker_running;
static struct qmi_handle wlfw_qmi, wlfw_board_qmi;
static bool wlfw_handle_open, board_handle_open;
static volatile uint32_t wl_server_node, wl_server_port;
static volatile bool wl_server_seen, wl_gone, wl_fw_ready, wl_msa_ready_ind, wl_init_done_ind, wl_rejuv_seen;

extern const struct darwin_qrtr_ops *darwin_mpss_qrtr(void);
extern bool darwin_mpss_service_present(unsigned service);
extern bool darwin_mpss_qmp_send(const char *text);
extern const uint8_t *darwin_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);
extern void darwin_qmi_set_transport(const struct darwin_qrtr_ops *ops);
extern lck_mtx_t darwin_smmu_lock;
extern int darwin_lx_start(void);
extern void darwin_lx_stop(void);
extern void darwin_wifi_join_given(uint64_t began);
extern void ml_io_unmap(vm_offset_t address, vm_size_t size);

static void
wlfw_fw_ready_fn(struct qmi_handle *qmi __unused, struct sockaddr_qrtr *sq __unused, struct qmi_txn *txn __unused, const void *decoded)
{
	(void)decoded;
	wl_fw_ready = true;
	darwin_say("wcn3990: WLFW FW_READY indication received\n");
}

static void
wlfw_msa_ind_fn(struct qmi_handle *qmi __unused, struct sockaddr_qrtr *sq __unused, struct qmi_txn *txn __unused, const void *decoded)
{
	(void)decoded;
	wl_msa_ready_ind = true;
	darwin_say("wcn3990: WLFW MSA_READY indication received\n");
}

static void
wlfw_init_done_fn(struct qmi_handle *qmi __unused, struct sockaddr_qrtr *sq __unused, struct qmi_txn *txn __unused, const void *decoded)
{
	(void)decoded;
	wl_init_done_ind = true;
	darwin_say("wcn3990: WLFW FW_INIT_DONE indication received\n");
}

static void
wlfw_rejuv_fn(struct qmi_handle *qmi, struct sockaddr_qrtr *sq, struct qmi_txn *txn __unused, const void *decoded)
{
	const struct wlfw_rejuv_req *r = decoded;
	struct qmi_txn ack;
	struct wlfw_resp_only ar = { 0 };
	struct sockaddr_qrtr peer = { .sq_family = AF_QIPCRTR, .sq_node = sq->sq_node, .sq_port = sq->sq_port };

	darwin_say("wcn3990: WLFW REJUVENATE indication (cause %u valid %u, subsys %u, line %u, fn %s); ACKing\n",
	    r->cause, r->cause_valid, r->subsys, r->line, r->fn_valid ? r->fn : "?");
	wl_rejuv_seen = true;
	if (qmi == NULL || qmi->sock == NULL) return;
	if (qmi_txn_init(qmi, &ack, resp_only_ei, &ar) >= 0) {
		if (qmi_send_request(qmi, &peer, &ack, WLFW_REJUVENATE_ACK_REQ, 0, empty_req_ei, &(struct { char z; }){ 0 }) >= 0) {
			(void)darwin_qmi_txn_wait_ms(&ack, 2000);
		} else {
			qmi_txn_cancel(&ack);
		}
	}
}

static const struct qmi_msg_handler wlfw_indications[] = {
	{ .type = QMI_INDICATION, .msg_id = WLFW_FW_READY_IND, .ei = empty_req_ei, .decoded_size = 1, .fn = wlfw_fw_ready_fn },
	{ .type = QMI_INDICATION, .msg_id = WLFW_MSA_READY_IND, .ei = empty_req_ei, .decoded_size = 1, .fn = wlfw_msa_ind_fn },
	{ .type = QMI_INDICATION, .msg_id = WLFW_FW_INIT_DONE_IND, .ei = empty_req_ei, .decoded_size = 1, .fn = wlfw_init_done_fn },
	{ .type = QMI_INDICATION, .msg_id = WLFW_REJUVENATE_IND, .ei = rejuv_ind_ei, .decoded_size = sizeof(struct wlfw_rejuv_req), .fn = wlfw_rejuv_fn },
	{ }
};

static int
wlfw_new_server(struct qmi_handle *qmi, struct qmi_service *service)
{
	wl_server_node = service->node;
	wl_server_port = service->port;
	wl_server_seen = true;
	wl_gone = false;
	darwin_say("wcn3990: WLFW server at node %u port %u (service %#x)\n", service->node, service->port, service->service);
	if (qmi != NULL && qmi->sock != NULL) {
		darwin_qmi_connect(qmi->sock, service->node, service->port);
	}
	return 0;
}

static void
wlfw_del_server(struct qmi_handle *qmi __unused, struct qmi_service *service __unused)
{
	wl_gone = true;
	wl_server_seen = false;
	darwin_say("wcn3990: WLFW server went away\n");
}

static const struct qmi_ops wlfw_ops = {
	.new_server = wlfw_new_server,
	.del_server = wlfw_del_server,
};

static int
wlfw_ask_on(struct qmi_handle *h, const char *what, int msg_id, size_t max_len, const struct qmi_elem_info *req_ei, const void *req,
    const struct qmi_elem_info *rsp_ei, void *rsp)
{
	struct qmi_txn txn;
	int ret = qmi_txn_init(h, &txn, rsp_ei, rsp);

	if (ret < 0) {
		darwin_say("wcn3990: %s: txn_init failed (%d)\n", what, ret);
		return ret;
	}
	ret = qmi_send_request(h, NULL, &txn, msg_id, max_len, req_ei, req);
	if (ret < 0) {
		darwin_say("wcn3990: %s: send failed (%d)\n", what, ret);
		qmi_txn_cancel(&txn);
		return ret;
	}
	ret = darwin_qmi_txn_wait_ms(&txn, 10000);
	if (ret < 0 || stopping) {
		darwin_say("wcn3990: %s: no answer (%d)%s\n", what, ret, stopping ? " (stopping)" : "");
		return ret < 0 ? ret : -EINTR;
	}
	return 0;
}

static int
wlfw_ask(const char *what, int msg_id, size_t max_len, const struct qmi_elem_info *req_ei, const void *req,
    const struct qmi_elem_info *rsp_ei, void *rsp)
{
	return wlfw_ask_on(&wlfw_qmi, what, msg_id, max_len, req_ei, req, rsp_ei, rsp);
}


static vm_offset_t rpmh_rsc_base;
static uint32_t rpmh_tcs_off;
static const struct cmd_db_header *rpmh_db;
static uint32_t rail_enable_addr[4];
static uint32_t rf_clock_enable_addr;
static bool rails_voted, rf_clock_on, qdss_clock_on, gpio_driven;
static uint32_t saved_gpio_cfg, saved_gpio_io;
static vm_offset_t wifi_tlmm;

static bool
wcn_rpmh_send(const uint32_t *addrs, const uint32_t *vals, unsigned n)
{
	const char *err;

	err = darwin_rpmh_send_shared(rpmh_rsc_base, rpmh_tcs_off, addrs, vals, n, leaving);
	if (err != NULL) {
		darwin_say("wcn3990: RPMh request failed: %s\n", err);
		return false;
	}
	return true;
}

static bool
wcn_rails_on(const struct darwin_board *b)
{
	uint32_t addrs[16], vals[16];
	unsigned n = 0;

	if (rails_voted) return true;
	if (rpmh_db == NULL) {
		rpmh_db = (const struct cmd_db_header *)ml_io_map_wcomb(b->rpmh.cmd_db, b->rpmh.cmd_db_size);
		rpmh_rsc_base = ml_io_map(b->rpmh.rsc, 0x10000);
		rpmh_tcs_off = b->rpmh.tcs_offset;
	}
	if (!rpmh_db || !darwin_cmd_db_valid(rpmh_db) || !rpmh_rsc_base) {
		darwin_say("wcn3990: RPMh database or RSC unavailable\n");
		return false;
	}
	for (unsigned i = 0; i < 4; i++) {
		uint32_t a = darwin_cmd_db_address(rpmh_db, b->rpmh.cmd_db_size, b->wifi_snoc.supplies[i]);
		if (a == 0 || ((a >> 16) & 15) != 4) {
			darwin_say("wcn3990: rail %s missing from VRM namespace (%#x)\n", b->wifi_snoc.supplies[i], a);
			return false;
		}
		rail_enable_addr[i] = a + 4;
		if (n + 3 > 16) return false;
		addrs[n] = a;     vals[n] = b->wifi_snoc.supply_mv[i]; n++;
		addrs[n] = a + 8; vals[n] = 7; n++;               /* LDO high power mode (HPM) */
		addrs[n] = a + 4; vals[n] = 1; n++;               /* enable */
	}
	if (!wcn_rpmh_send(addrs, vals, n)) {
		return false;
	}
	rails_voted = true;
	darwin_say("wcn3990: four RPMh supply rails voted on\n");
	return true;
}

int darwin_wcn3990_assign_mem(uint64_t address, uint32_t size, const uint32_t *dst, unsigned count, uint32_t perm);

static bool
wcn_assign_msa_one(uint64_t address, uint32_t size, bool secure)
{
	const uint32_t vmids[] = { 15, 24, 25 };
	return darwin_wcn3990_assign_mem(address, size, vmids, secure ? 2 : 3, 6) == 0;
}
static bool
wcn_qdss_clock(bool on)
{
	if (!on && !qdss_clock_on) return true;
	bool ok = darwin_mpss_qmp_send(on ? "{class: clock, res: qdss, val: 1}" : "{class: clock, res: qdss, val: 0}");
	darwin_say("wcn3990: QDSS clock vote %s: %s\n", on ? "on" : "off", ok ? "accepted" : "not accepted");
	if (ok) qdss_clock_on = on;
	return ok;
}

static bool
wcn_power_on(const struct darwin_board *b)
{
	if (!wcn_rails_on(b)) return false;

	if (b->wifi_snoc.wlan_en_gpio >= 0) {
		wifi_tlmm = ml_io_map(b->pins.tlmm + b->wifi_snoc.wlan_en_tlmm_offset, 0x100000);
		if (wifi_tlmm == 0) {
			darwin_say("wcn3990: TLMM window for WLAN_EN could not be mapped\n");
			return false;
		}
		vm_offset_t cfg_addr = wifi_tlmm + 0x1000u * (uint32_t)b->wifi_snoc.wlan_en_gpio;
		vm_offset_t io_addr = cfg_addr + 4u;
		saved_gpio_cfg = rd(cfg_addr);
		saved_gpio_io = rd(io_addr);
		wr(io_addr, 0);
		wr(cfg_addr, (7u << 6) | (1u << 9));
		wr(io_addr, 2u);
		(void)rd(io_addr);
		gpio_driven = true;
		darwin_say("wcn3990: WLAN_EN GPIO%d driven high (cfg %#x -> %#x, io %#x -> %#x)\n",
		    b->wifi_snoc.wlan_en_gpio, saved_gpio_cfg, rd(cfg_addr), saved_gpio_io, rd(io_addr));
	}

	if (b->wifi_snoc.rf_clock != NULL && b->wifi_snoc.rf_clock[0] != 0) {
		uint32_t a = darwin_cmd_db_address(rpmh_db, b->rpmh.cmd_db_size, b->wifi_snoc.rf_clock);
		if (a != 0) {
			rf_clock_enable_addr = a + 4;
			uint32_t aa = rf_clock_enable_addr, vv = 1;
			if (wcn_rpmh_send(&aa, &vv, 1)) {
				rf_clock_on = true;
				darwin_say("wcn3990: RF clock %s voted on at %#x\n", b->wifi_snoc.rf_clock, a);
			}
		}
	}
	return wcn_qdss_clock(true);
}

/* Release only what we voted on (never sleep; called on return to the loader as well). */
static void
wcn_power_off(const struct darwin_board *b)
{
	if (rf_clock_on && rf_clock_enable_addr) {
		uint32_t a = rf_clock_enable_addr, v = 0;
		wcn_rpmh_send(&a, &v, 1);
		rf_clock_on = false;
	}
	if (!leaving) (void)wcn_qdss_clock(false);
	if (gpio_driven && b != NULL && wifi_tlmm != 0 && b->wifi_snoc.wlan_en_gpio >= 0) {
		vm_offset_t cfg_addr = wifi_tlmm + 0x1000u * (uint32_t)b->wifi_snoc.wlan_en_gpio;
		wr(cfg_addr + 4u, saved_gpio_io & 2u);
		wr(cfg_addr, saved_gpio_cfg);
		gpio_driven = false;
	}
	if (rails_voted && b != NULL) {
		uint32_t addrs[4], vals[4];
		unsigned n = 0;
		for (unsigned i = 0; i < 4; i++) {
			if (!rail_enable_addr[i]) continue;
			addrs[n] = rail_enable_addr[i];
			vals[n] = 0;
			n++;
		}
		if (n) wcn_rpmh_send(addrs, vals, n);
		rails_voted = false;
	}
}

/* ---- XNU side for the upstream ath10k driver object (kernel/lx-ath10k) --------------------------- */

/* Allocate stream matches and context banks under the same lock as audio and Wi-Fi. */
static const uint32_t cb_offsets[] = {
	SMMU_CB_TCR2, SMMU_CB_TCR, SMMU_CB_TTBR0, SMMU_CB_TTBR0 + 4,
	SMMU_CB_TTBR1, SMMU_CB_TTBR1 + 4, SMMU_CB_MAIR0, SMMU_CB_MAIR1
};
static struct {
	bool on, programmed;
	uint32_t page, pages, match, ctx;
	uint32_t old_smr, old_s2cr, old_sctlr, old_cbar, old_cba2r;
	uint32_t old_cb[sizeof(cb_offsets) / sizeof(cb_offsets[0])];
	vm_offset_t regs, tables;
	unsigned table_count;
} wcn_smmu;

#define WCN_SMMU_SCTLR_ON   (1u << 0 | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 8 | 1u << 12)
#define WCN_PTE_NORMAL      (3ull | 1ull << 6 | 2ull << 8 | 1ull << 10 | 1ull << 11)
#define WCN_PTE_ADDR        0x0000fffffffff000ull


static struct {
	uint64_t address;
	uint32_t size;
	uint32_t count;
	uint32_t vmid[3];
} msa_regions[WLFW_MAX_MEM_REG];
static vm_offset_t wcn_scm_page;
static bool wcn_runtime_up, wcn_lx_started;

/* Hand off only after the station is live. No second RPMh vote or release
 * by Bluetooth: the two transports share the same regulator resources. */
bool
darwin_wcn3990_bt_ready(void)
{
	return __atomic_load_n(&wcn_lx_started, __ATOMIC_ACQUIRE) && !stopping && rails_voted && rf_clock_on;
}

bool
darwin_wcn3990_stopping(void)
{
	return stopping;
}

int
darwin_wcn3990_resources(uint32_t *base, uint32_t *length, uint64_t *msa, uint32_t *msa_size, uint32_t *first_irq)
{
	const struct darwin_board *b = darwin_board();
	if (!b || !b->wifi_snoc.icnss || !b->wifi_snoc.membase_size || !b->wifi_snoc.msa_base ||
	    !b->wifi_snoc.msa_size || b->wifi_snoc.ce_intid < 32 || b->wifi_snoc.ce_intid > 1008)
		return -EINVAL;
	*base = b->wifi_snoc.icnss;
	*length = b->wifi_snoc.membase_size;
	*msa = b->wifi_snoc.msa_base;
	*msa_size = b->wifi_snoc.msa_size;
	*first_irq = b->wifi_snoc.ce_intid;
	return 0;
}
/* Shared SCM page allocated once in the worker thread; used by QMI permission changes and quiesce. */
static bool
wcn_scm_page_ready(void)
{
	if (wcn_scm_page != 0) return true;
	if (kmem_alloc(kernel_map, &wcn_scm_page, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		wcn_scm_page = 0;
		return false;
	}
	return true;
}

static bool
wcn_scm_send_page(uint64_t address, uint32_t size, const uint32_t *srcs, unsigned ns,
    const uint32_t *dsts, uint32_t dperm, unsigned nd)
{
	if (wcn_scm_page == 0 || ns == 0 || ns > 12 || nd == 0 || nd > 4) return false;
	uint64_t *region = (uint64_t *)wcn_scm_page, *more = (uint64_t *)(wcn_scm_page + 240);
	uint32_t *src = (uint32_t *)(wcn_scm_page + 64);
	struct { uint32_t vmid, perm; uint64_t context; uint32_t context_size, unused; } *dst = (void *)(wcn_scm_page + 128);

	bzero((void *)wcn_scm_page, PAGE_SIZE);
	region[0] = address;
	region[1] = size;
	for (unsigned i = 0; i < ns; i++) src[i] = srcs[i];
	for (unsigned i = 0; i < nd; i++) {
		dst[i].vmid = dsts[i];
		dst[i].perm = dperm;
	}
	uint64_t pa = kvtophys(wcn_scm_page);
	more[0] = ns * sizeof(uint32_t);
	more[1] = pa + 128;
	more[2] = nd * sizeof(dst[0]);
	more[3] = 0;
	darwin_cache_flush(wcn_scm_page, wcn_scm_page + PAGE_SIZE);
	darwin_barrier();
	uint64_t answer = ~0ull;
	int32_t res = darwin_scm_once4(SCM_64 | SCM_SIP | SCM_CALL(0xc, 0x16), 0x1117, pa, 16, pa + 64,
	    pa + 240, &answer);
	darwin_say("wcn3990: MP_ASSIGN %#llx+%#x srcs=%u dsts=%u: result %d answer %#llx\n",
	    (unsigned long long)address, size, ns, nd, res, (unsigned long long)answer);
	return res == 0 && answer == 0;
}

/* Record ownership only after a successful SCM call. An overlapping or
 * resized region is never a retry of a previous request. */
int
darwin_wcn3990_assign_mem(uint64_t address, uint32_t size, const uint32_t *dst, unsigned count, uint32_t perm)
{
	const struct darwin_board *b = darwin_board();
	const uint32_t hlos = 3;
	bool release = count == 1 && dst && dst[0] == hlos;
	if (!b || !address || !size || ((address | size) & 4095) || !dst || perm != 6 ||
	    address < b->wifi_snoc.msa_base || size > b->wifi_snoc.msa_size ||
	    address - b->wifi_snoc.msa_base > b->wifi_snoc.msa_size - size)
		return -EINVAL;
	if (!release && ((count != 2 && count != 3) || dst[0] != 15 || dst[1] != 24 || (count == 3 && dst[2] != 25)))
		return -EINVAL;

	unsigned slot = WLFW_MAX_MEM_REG;
	for (unsigned i = 0; i < WLFW_MAX_MEM_REG; i++) {
		if (!msa_regions[i].address) {
			slot = i;
			continue;
		}
		if (address == msa_regions[i].address && size == msa_regions[i].size) {
			if (!release) {
				return count == msa_regions[i].count &&
				    !memcmp(dst, msa_regions[i].vmid, count * sizeof(*dst)) ? 0 : -EBUSY;
			}
			if (!wcn_scm_send_page(address, size, msa_regions[i].vmid, msa_regions[i].count, dst, perm, 1))
				return -EIO;
			bzero(&msa_regions[i], sizeof(msa_regions[i]));
			return 0;
		}
		if (address < msa_regions[i].address + msa_regions[i].size && msa_regions[i].address < address + size)
			return -EINVAL;
	}
	if (release)
		return -ENOENT;
	if (slot == WLFW_MAX_MEM_REG)
		return -ENOSPC;
	if (!wcn_scm_page_ready())
		return -ENOMEM;
	if (!wcn_scm_send_page(address, size, &hlos, 1, dst, perm, count))
		return -EIO;
	msa_regions[slot].address = address;
	msa_regions[slot].size = size;
	msa_regions[slot].count = count;
	memcpy(msa_regions[slot].vmid, dst, count * sizeof(*dst));
	return 0;
}

static vm_offset_t
wcn_cb_reg(void)
{
	return wcn_smmu.regs + (wcn_smmu.pages + wcn_smmu.ctx) * wcn_smmu.page;
}

static void
wcn_smmu_restore(void)
{
	if (!wcn_smmu.programmed)
		return;
	vm_offset_t regs = wcn_smmu.regs;
	vm_offset_t cb = wcn_cb_reg();
	wr(regs + SMMU_S2CR(wcn_smmu.match), 2u << 16);
	darwin_barrier();
	wr(regs + SMMU_SMR(wcn_smmu.match), wcn_smmu.old_smr);
	wr(cb + SMMU_CB_SCTLR, 0);
	darwin_barrier();
	for (unsigned i = 0; i < sizeof(cb_offsets) / sizeof(cb_offsets[0]); i++)
		wr(cb + cb_offsets[i], wcn_smmu.old_cb[i]);
	wr(regs + wcn_smmu.page + SMMU_CBAR(wcn_smmu.ctx), wcn_smmu.old_cbar);
	wr(regs + wcn_smmu.page + SMMU_CBA2R(wcn_smmu.ctx), wcn_smmu.old_cba2r);
	wr(cb + SMMU_CB_SCTLR, wcn_smmu.old_sctlr);
	wr(regs + SMMU_S2CR(wcn_smmu.match), wcn_smmu.old_s2cr);
	darwin_barrier();
	wcn_smmu.on = false;
	wcn_smmu.programmed = false;
	darwin_say("wcn3990: SMMU stream %#x mapping removed\n", darwin_board()->wifi_snoc.stream);
}

static void
wcn_lx_teardown(void)
{
	const uint32_t hlos = 3;
	for (unsigned i = 0; i < WLFW_MAX_MEM_REG; i++) {
		uint64_t address = msa_regions[i].address;
		if (address && darwin_wcn3990_assign_mem(address, msa_regions[i].size, &hlos, 1, 6))
			darwin_say("wcn3990: could not return MSA %#llx to HLOS\n", (unsigned long long)address);
	}
	if (wcn_smmu.programmed) {
		if (!leaving)
			lck_mtx_lock(&darwin_smmu_lock);
		wcn_smmu_restore();
		if (!leaving)
			lck_mtx_unlock(&darwin_smmu_lock);
	}
	wcn_runtime_up = false;
	wcn_power_off(darwin_board());
}
int
darwin_wcn3990_power(bool on)
{
	const struct darwin_board *b = darwin_board();

	if (on) {
		if (wcn_runtime_up) return 0;
		if (!wcn_power_on(b)) {
			wcn_power_off(b);
			return -EIO;
		}
		wcn_runtime_up = true;
		return 0;
	}
	if (!wcn_runtime_up) return 0;
	wcn_power_off(b);
	wcn_runtime_up = false;
	return 0;
}

bool
darwin_wcn3990_board_file(const char *name, uint64_t *size, const uint8_t **data)
{
	const uint8_t *p = darwin_image_file("fw", name, size, NULL);
	if (!p) return false;
	*data = p;
	return true;
}

static uint64_t *
wcn_smmu_next_table(uint64_t *entry)
{
	for (unsigned i = 0; i < wcn_smmu.table_count; i++) {
		uint64_t *tab = (uint64_t *)(wcn_smmu.tables + 4096 * i);
		if ((*entry & 3) == 3 && kvtophys((vm_offset_t)tab) == (*entry & WCN_PTE_ADDR)) return tab;
	}
	if (wcn_smmu.table_count >= 64) return NULL;
	unsigned idx = wcn_smmu.table_count++;
	uint64_t *tab = (uint64_t *)(wcn_smmu.tables + 4096 * idx);
	*entry = kvtophys((vm_offset_t)tab) | 3;
	return tab;
}

static bool
wcn_smmu_insert(uint64_t iova, uint64_t phys, uint32_t size)
{
	uint64_t *root = (uint64_t *)wcn_smmu.tables;
	for (uint64_t off = 0; off < size; off += 4096) {
		uint64_t at = iova + off;
		uint64_t *l2 = wcn_smmu_next_table(&root[(at >> 30) & 0x1ff]);
		uint64_t *l3 = l2 ? wcn_smmu_next_table(&l2[(at >> 21) & 0x1ff]) : NULL;
		if (!l3) return false;
		l3[(at >> 12) & 0x1ff] = (phys + off) | WCN_PTE_NORMAL;
	}
	darwin_cache_flush(wcn_smmu.tables, wcn_smmu.tables + 4096 * wcn_smmu.table_count);
	darwin_barrier();
	return true;
}

static bool
wcn_smmu_tlb_sync(void)
{
	uint32_t cb = (uint32_t)(wcn_cb_reg() - wcn_smmu.regs);
	wr(wcn_smmu.regs + cb + 0x610, wcn_smmu.ctx);
	wr(wcn_smmu.regs + cb + 0x7f0, 1);
	darwin_barrier();
	for (unsigned ms = 0; ms < 200; ms++) {
		if (!(rd(wcn_smmu.regs + cb + 0x7f4) & 1)) return true;
		darwin_wait_ms(1, leaving);
	}
	return false;
}

bool
darwin_wcn3990_map_dma(uint64_t physical, uint32_t size, uint64_t *iova_out)
{
	static uint64_t next_iova = 0xa0000000ull;
	if (!wcn_smmu.on) {
		darwin_say("wcn3990-smmu: pool mapping requested before SMMU context is on!\n");
		return false;
	}
	uint64_t iova = next_iova;
	if (!size || (physical & 4095) || size > 0x10000000u || !iova_out)
		return false;
	uint32_t aligned = (size + 4095) & ~4095u;
	if (iova > 0xb0000000ull - aligned || physical > (1ull << 36) - aligned)
		return false;
	if (!wcn_smmu_insert(iova, physical, aligned) || !wcn_smmu_tlb_sync()) {
		darwin_say("wcn3990-smmu: inserting pool DMA (%#x bytes) failed\n", size);
		return false;
	}
	next_iova = iova + aligned;
	*iova_out = iova;
	darwin_say("wcn3990-smmu: mapped pool DMA phys %#llx -> radio IOVA %#llx (%u KB)\n",
	    (unsigned long long)physical, (unsigned long long)iova, size >> 10);
	return true;
}

static int
wcn_smmu_setup_locked(void)
{
	const struct darwin_board *b = darwin_board();

	if (wcn_smmu.on) return 0;
	darwin_say("wcn3990-smmu: starting SMMU setup for stream %#x mask %#x at SMMU %#x\n",
	    b->wifi_snoc.stream, b->wifi_snoc.stream_mask, b->wifi_snoc.smmu);

	/* 1. Power ANOC2 TBU2 ("hlos1_vote_aggre_noc_mmu_tbu2_gdsc"): FDT qcom,gdsc@0x17d048
	 *    is an absolute physical address under /soc. Clear SW_COLLAPSE, poll PWR_ON (bit 31). */
	{
		uint32_t gdscr_pa = 0x17d048u;
		vm_offset_t gdscr_page = ml_io_map_unmappable(gdscr_pa & ~(vm_offset_t)PAGE_MASK, PAGE_SIZE, VM_WIMG_IO);
		if (!gdscr_page) return -EIO;
		{
			vm_offset_t gdscr = gdscr_page + (gdscr_pa & PAGE_MASK);
			uint32_t before = rd(gdscr);
			darwin_say("wcn3990-smmu: TBU2 GDSCR at %#x before = %#x\n", gdscr_pa, before);
			if (before & 1u) {
				wr(gdscr, before & ~1u);
				darwin_barrier();
			}
			uint32_t after = before;
			for (unsigned t = 0; t < 100; t++) {
				after = rd(gdscr);
				if (after & (1u << 31)) break;
				darwin_wait_ms(1, leaving);
			}
			darwin_say("wcn3990-smmu: TBU2 GDSCR after = %#x (powered %u)\n", after, !!(after & (1u << 31)));
			ml_io_unmap(gdscr_page, PAGE_SIZE);
			if (!(after & (1u << 31))) {
				darwin_say("wcn3990-smmu: ANOC2 TBU2 did not power on; not enabling SMMU routing\n");
				return -EIO;
			}
		}
	}

	/* 2. Map SMMU registers (1 MiB: global + context banks). */
	wcn_smmu.regs = ml_io_map(b->wifi_snoc.smmu, 0x100000);
	if (!wcn_smmu.regs) {
		darwin_say("wcn3990-smmu: cannot map SMMU registers\n");
		return -EIO;
	}
	uint32_t scr0 = rd(wcn_smmu.regs + 0x0), idr0 = rd(wcn_smmu.regs + 0x20), idr1 = rd(wcn_smmu.regs + 0x24);
	darwin_say("wcn3990-smmu: SCR0=%#x IDR0=%#x IDR1=%#x\n", scr0, idr0, idr1);
	if (idr0 == 0 || (scr0 & (1u << 3))) {
		darwin_say("wcn3990-smmu: unsupported SMMU geometry\n");
		return -EIO;
	}
	wcn_smmu.page = (idr1 >> 31) ? 0x10000 : 0x1000;
	wcn_smmu.pages = 2u << ((idr1 >> 28) & 7);
	uint32_t matches = idr0 & 0xff, contexts = idr1 & 0xff;
	uint32_t stream = b->wifi_snoc.stream, smask = b->wifi_snoc.stream_mask;
	if (2 * wcn_smmu.pages * wcn_smmu.page != 0x100000 || contexts > wcn_smmu.pages ||
	    !matches || matches > 256 || !contexts || stream > 0x7fff || smask > 0x7fff)
		return -EINVAL;

	bool used_ctx[256] = { false };
	wcn_smmu.match = ~0u;
	for (uint32_t n = 0; n < matches; n++) {
		uint32_t smr = rd(wcn_smmu.regs + SMMU_SMR(n));
		uint32_t s2cr = rd(wcn_smmu.regs + SMMU_S2CR(n));
		if (smr & (1u << 31)) {
			used_ctx[s2cr & 0xff] = true;
			if (((smr ^ stream) & ~(smr >> 16 | smask) & 0x7fff) == 0) {
				darwin_say("wcn3990-smmu: stream %#x already in use by SMR %u\n", stream, n);
				return -EBUSY;
			}
		} else if (wcn_smmu.match == ~0u) {
			wcn_smmu.match = n;
			wcn_smmu.old_smr = smr;
			wcn_smmu.old_s2cr = s2cr;
		}
	}
	wcn_smmu.ctx = ~0u;
	for (uint32_t c = 0; c < contexts && c < 128; c++) {
		if (used_ctx[c]) continue;
		uint32_t cb_off = (wcn_smmu.pages + c) * wcn_smmu.page;
		uint32_t sctlr = rd(wcn_smmu.regs + cb_off);
		if (!(sctlr & 1)) { wcn_smmu.ctx = c; wcn_smmu.old_sctlr = sctlr; break; }
	}
	darwin_say("wcn3990-smmu: chosen match %u, context %u, page %#x pages %u\n", wcn_smmu.match, wcn_smmu.ctx, wcn_smmu.page, wcn_smmu.pages);
	if (wcn_smmu.match == ~0u || wcn_smmu.ctx >= contexts || wcn_smmu.ctx >= 128) return -ENOSPC;

	/* 4. Allocate 64 pages of page tables (root + L2/L3). */
	if (kmem_alloc(kernel_map, &wcn_smmu.tables, 64 * PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS)
		return -ENOMEM;
	wcn_smmu.table_count = 1;
	darwin_say("wcn3990-smmu: tables at va %#lx pa %#llx\n", wcn_smmu.tables, (unsigned long long)kvtophys(wcn_smmu.tables));

	/* Map MSA 1:1 now. */
	if (!wcn_smmu_insert(b->wifi_snoc.msa_base, b->wifi_snoc.msa_base, b->wifi_snoc.msa_size)) {
		darwin_say("wcn3990-smmu: inserting MSA into tables failed\n");
		return -ENOMEM;
	}
	darwin_say("wcn3990-smmu: MSA inserted into tables; programming context bank\n");

	uint64_t root = kvtophys(wcn_smmu.tables) | ((uint64_t)wcn_smmu.ctx << 48);
	uint32_t cbase_off = (wcn_smmu.pages + wcn_smmu.ctx) * wcn_smmu.page;
	uint32_t sbase_off = wcn_smmu.page;
	uint32_t g_off = 0x800 + 4 * wcn_smmu.match, c_off = 0xc00 + 4 * wcn_smmu.match;
	uint32_t smr_val = (1u << 31) | (smask << 16) | stream, s2cr_val = wcn_smmu.ctx;

	wcn_smmu.old_cbar = rd(wcn_smmu.regs + sbase_off + SMMU_CBAR(wcn_smmu.ctx));
	wcn_smmu.old_cba2r = rd(wcn_smmu.regs + sbase_off + SMMU_CBA2R(wcn_smmu.ctx));
	for (unsigned i = 0; i < sizeof(cb_offsets) / sizeof(cb_offsets[0]); i++)
		wcn_smmu.old_cb[i] = rd(wcn_cb_reg() + cb_offsets[i]);
	wcn_smmu.programmed = true;
	wr(wcn_cb_reg() + SMMU_CB_SCTLR, 0);
	wr(wcn_smmu.regs + sbase_off + SMMU_CBA2R(wcn_smmu.ctx), SMMU_CBA2R_64_BIT);
	wr(wcn_smmu.regs + sbase_off + SMMU_CBAR(wcn_smmu.ctx), SMMU_CBAR_STAGE_1);
	wr(wcn_cb_reg() + SMMU_CB_TCR2, SMMU_TCR2);
	wr(wcn_cb_reg() + SMMU_CB_TCR, SMMU_TCR_39_BITS);
	wr(wcn_cb_reg() + SMMU_CB_TTBR0, (uint32_t)root);
	wr(wcn_cb_reg() + SMMU_CB_TTBR0 + 4, (uint32_t)(root >> 32));
	wr(wcn_cb_reg() + SMMU_CB_TTBR1, 0);
	wr(wcn_cb_reg() + SMMU_CB_TTBR1 + 4, 0);
	wr(wcn_cb_reg() + SMMU_CB_MAIR0, SMMU_MAIR0);
	wr(wcn_cb_reg() + SMMU_CB_MAIR1, 0);
	wr(wcn_cb_reg() + SMMU_CB_FSR, SMMU_FSR_ALL);
	darwin_barrier();
	darwin_say("wcn3990-smmu: context registers written (CBAR=%#x SCTLR=%#x), syncing TLB\n",
	    rd(wcn_smmu.regs + sbase_off + 4 * wcn_smmu.ctx), rd(wcn_smmu.regs + cbase_off + 0x00));

	if (!wcn_smmu_tlb_sync()) {
		darwin_say("wcn3990-smmu: TLB sync timed out\n");
		return -EIO;
	}
	wr(wcn_smmu.regs + cbase_off + 0x00, WCN_SMMU_SCTLR_ON);
	wr(wcn_smmu.regs + c_off, s2cr_val);
	wr(wcn_smmu.regs + g_off, smr_val);
	darwin_barrier();

	uint32_t smr_rb = rd(wcn_smmu.regs + g_off), s2cr_rb = rd(wcn_smmu.regs + c_off);
	uint32_t sctlr_rb = rd(wcn_smmu.regs + cbase_off + 0x00);
	darwin_say("wcn3990-smmu: readback SMR=%#x (want %#x) S2CR=%#x (want %#x) SCTLR=%#x\n",
	    smr_rb, smr_val, s2cr_rb, s2cr_val, sctlr_rb);
	if (smr_rb != smr_val || (s2cr_rb & 0x300ff) != wcn_smmu.ctx || !(sctlr_rb & 1)) {
		darwin_say("wcn3990-smmu: register readback mismatch\n");
		return -EIO;
	}
	wcn_smmu.on = true;
	darwin_say("wcn3990-smmu: SMMU context %u active for stream %#x\n", wcn_smmu.ctx, stream);
	return 0;
}

int
darwin_wcn3990_smmu_context_setup(void)
{
	lck_mtx_lock(&darwin_smmu_lock);
	int error = wcn_smmu_setup_locked();
	if (error)
		wcn_smmu_restore();
	lck_mtx_unlock(&darwin_smmu_lock);
	return error;
}
int
darwin_wcn3990_bind_qrtr(void)
{
	const struct darwin_qrtr_ops *qrtr = darwin_mpss_qrtr();

	if (!qrtr) return -1;
	darwin_qmi_set_transport(qrtr);
	darwin_say("wcn3990: QMI handle_init transport bound to MPSS QRTR\n");
	return 0;
}


/* Non-BMI firmware metadata for WCN3990 HL 3.0: the image itself runs in MPSS (wlanmdsp.mbn);
 * this describes its WMI/HTT op versions and the WOWLAN, MGMT_TX_BY_REF and NON_BMI feature bits to ath10k/core.c. */
static const uint8_t wcn_fw_meta_block[] __attribute__((aligned(4))) = {
	'Q','C','A','-','A','T','H','1','0','K',0,0, /* 11-byte magic incl. NUL, aligned to 12 */
	2,0,0,0, 4,0,0,0, 0x40,0x00,0x0c,0,    /* ATH10K_FW_IE_FEATURES: bits 6 WOWLAN, 18 MGMT_TX_BY_REF, 19 NON_BMI */
	5,0,0,0, 4,0,0,0, 4,0,0,0,             /* ATH10K_FW_IE_WMI_OP_VERSION = 4 (TLV) */
	6,0,0,0, 4,0,0,0, 3,0,0,0,             /* ATH10K_FW_IE_HTT_OP_VERSION = 3 (TLV) */
};

int
darwin_wcn3990_firmware_file(const char *name, const void **data, unsigned long *size)
{
	const char *last = strrchr(name, '/');
	last = last ? last + 1 : name;
	if (!strcmp(last, "firmware-5.bin")) {
		*data = wcn_fw_meta_block;
		*size = sizeof(wcn_fw_meta_block);
		return 0;
	}
	if (!strcmp(last, "board.bin")) {
		uint64_t sz = 0;
		const uint8_t *p = NULL;
		if (darwin_wcn3990_board_file("bdwlan.bin", &sz, &p)) {
			*data = p; *size = (unsigned long)sz;
			return 0;
		}
		return -ENOENT;
	}
	return -ENOENT;
}

static void
wcn3990_start_station(void)
{
	uint64_t began = now_us();
	darwin_say("wcn3990: Darwin Wi-Fi mode (wcn3990=2): waiting for MPSS QRTR (modem_keep=1 required)\n");
	for (unsigned ms = 0; ms < 90000 && !stopping; ms += 250) {
		if (darwin_mpss_qrtr() != NULL && darwin_mpss_service_present(0x45)) break;
		darwin_wait_ms(250, leaving);
	}
	if (darwin_mpss_qrtr() == NULL || !darwin_mpss_service_present(0x45) || stopping) {
		darwin_say("wcn3990: WLFW service 0x45 did not appear on MPSS within 90 s; not starting ath10k\n");
		return;
	}
	darwin_say("wcn3990: WLFW service 0x45 is up on MPSS; voting radio power, RF clock and QDSS before ath10k start\n");
	if (!wcn_scm_page_ready()) {
		darwin_say("wcn3990: no page for TrustZone permission changes\n");
		return;
	}
	if (darwin_wcn3990_power(true) != 0) {
		darwin_say("wcn3990: radio power vote failed before ath10k start\n");
		return;
	}
	darwin_say("wcn3990: starting upstream ath10k\n");
	if (darwin_lx_start() != 0) {
		darwin_say("wcn3990: ath10k driver did not attach on this run; cleaning up\n");
		darwin_lx_stop();
		wcn_lx_teardown();
	} else {
		__atomic_store_n(&wcn_lx_started, true, __ATOMIC_RELEASE);
		darwin_say("wcn3990: station registered with Darwin\n");
		if (!stopping)
			darwin_wifi_join_given(began);
	}
}

static bool
wcn_handshake(uint32_t msa_size_arg, uint32_t do_assign, int *board_id)
{
	struct wlfw_ind_req ind = { .fw_ready_enable_valid = 1, .fw_ready_enable = 1,
	    .msa_ready_enable_valid = 1, .msa_ready_enable = 1, .pin_connect_result_enable_valid = 1, .pin_connect_result_enable = 1,
	    .client_id_valid = 1, .client_id = WLFW_CLIENT_ID, .fw_init_done_enable_valid = 1, .fw_init_done_enable = 1 };
	struct wlfw_ind_resp ir = { 0 };

	if (wlfw_ask("IND_REGISTER", WLFW_IND_REGISTER_REQ, 50, ind_req_ei, &ind, ind_resp_ei, &ir) != 0) return false;
	darwin_say("wcn3990: IND_REGISTER result %u error %u fw_status %#llx (FW_READY 0x02, MSA_READY 0x04)\n",
	    ir.resp.result, ir.resp.error, (unsigned long long)ir.fw_status);
	if (ir.resp.result != 0) return false;
	if (ir.fw_status_valid && (ir.fw_status & 0x02ull)) {
		wl_fw_ready = true;
		return true;
	}

	struct wlfw_host_cap_req hc = { .daemon_support_valid = 1, .daemon_support = 0,
	    .bdf_support_valid = 1, .bdf_support = 1, .bdf_cache_support_valid = 1, .bdf_cache_support = 0 };
	struct wlfw_resp_only hr = { 0 };
	if (wlfw_ask("HOST_CAP", WLFW_HOST_CAP_REQ, 189, host_cap_req_ei, &hc, resp_only_ei, &hr) != 0) return false;
	darwin_say("wcn3990: HOST_CAP result %u error %u\n", hr.resp.result, hr.resp.error);

	struct wlfw_msa_info_req mi = { .msa_addr = darwin_board()->wifi_snoc.msa_base, .size = msa_size_arg };
	struct wlfw_msa_info_resp mr = { 0 };
	if (wlfw_ask("MSA_INFO", WLFW_MSA_INFO_REQ, 18, msa_info_req_ei, &mi, msa_info_resp_ei, &mr) != 0) return false;
	darwin_say("wcn3990: MSA_INFO result %u error %u: %u regions\n", mr.resp.result, mr.resp.error, mr.mem_region_info_len);
	if (mr.resp.result != 0 || mr.mem_region_info_len > WLFW_MAX_MEM_REG) return false;
	for (uint32_t i = 0; i < mr.mem_region_info_len; i++) {
		darwin_say("wcn3990:   MSA region %u at %#llx size %#x secure %u\n", i,
		    (unsigned long long)mr.mem_region_info[i].region_addr, mr.mem_region_info[i].size, mr.mem_region_info[i].secure_flag);
	}

	/* Upstream ath10k waits 20 ms between MSA_INFO and the XPU/TrustZone permission update. */
	darwin_wait_ms(20, leaving);
	if (do_assign) {
		for (uint32_t i = 0; i < mr.mem_region_info_len; i++) {
			if (!wcn_assign_msa_one(mr.mem_region_info[i].region_addr, mr.mem_region_info[i].size, mr.mem_region_info[i].secure_flag != 0)) {
				darwin_say("wcn3990: MSA permission grant failed; stopping before MSA_READY\n");
				return false;
			}
		}
	}

	struct wlfw_resp_only rr = { 0 };
	if (wlfw_ask("MSA_READY", WLFW_MSA_READY_REQ, 0, empty_req_ei, &(struct { char z; }){0}, resp_only_ei, &rr) != 0) return false;
	darwin_say("wcn3990: MSA_READY result %u error %u\n", rr.resp.result, rr.resp.error);
	if (rr.resp.result != 0) return false;

	struct wlfw_cap_resp cap = { 0 };
	if (wlfw_ask("CAP", WLFW_CAP_REQ, 0, empty_req_ei, &(struct { char z; }){0}, cap_resp_ei, &cap) != 0) return false;
	darwin_say("wcn3990: CAP result %u error %u chip_id %#x family %#x board_id %#x soc_id %#x fw_version %#x build %s\n",
	    cap.resp.result, cap.resp.error, cap.chip_info.chip_id, cap.chip_info.chip_family,
	    cap.board_info.board_id, cap.soc_info.soc_id, cap.fw_version_info.fw_version,
	    cap.fw_build_id_valid ? cap.fw_build_id : "?");
	if (board_id != NULL) *board_id = (int)cap.board_info.board_id;
	return cap.resp.result == 0;
}

static bool
wcn_bdf_download(struct qmi_handle *h, const uint8_t *bdf, uint64_t bdf_size)
{
	uint32_t segs = (uint32_t)((bdf_size + WLFW_MAX_DATA_SIZE - 1) / WLFW_MAX_DATA_SIZE);
	bool ok = true;

	for (uint32_t s = 0; s < segs && ok; s++) {
		uint32_t off = s * WLFW_MAX_DATA_SIZE;
		uint32_t n = (uint32_t)bdf_size - off;
		if (n > WLFW_MAX_DATA_SIZE) n = WLFW_MAX_DATA_SIZE;
		struct wlfw_bdf_req br;
		memset(&br, 0, sizeof(br));
		br.valid = 1;
		br.file_id_valid = 1; br.file_id = 0;
		br.total_size_valid = 1; br.total_size = (uint32_t)bdf_size;
		br.seg_id_valid = 1; br.seg_id = s;
		br.data_valid = 1; br.data_len = n;
		memcpy(br.data, bdf + off, n);
		br.end_valid = 1; br.end = (s + 1 == segs) ? 1 : 0;
		br.bdf_type_valid = 0;                    /* upstream ath10k leaves optional bdf_type unset */
		struct wlfw_resp_only brr = { 0 };
		char lbl[32];
		snprintf(lbl, sizeof(lbl), "BDF seg %u/%u", s + 1, segs);
		if (wlfw_ask_on(h, lbl, WLFW_BDF_DOWNLOAD_REQ, 6182, bdf_req_ei, &br, resp_only_ei, &brr) != 0) {
			darwin_say("wcn3990: BDF seg %u/%u transport failed\n", s + 1, segs);
			ok = false;
		} else if (brr.resp.result != 0) {
			/* Upstream ath10k: end=1 triggers a CRC check many released BDFs fail
			 * (QMI_ERR_MALFORMED_MSG_V01); the firmware still uses the board data. */
			if (br.end == 1 && brr.resp.error == QMI_ERR_MALFORMED_MSG_V01) {
				darwin_say("wcn3990: BDF last segment returned CRC error (result %u error %u), continuing as upstream ath10k does\n",
				    brr.resp.result, brr.resp.error);
			} else {
				darwin_say("wcn3990: BDF seg %u/%u rejected: result %u error %u\n", s + 1, segs, brr.resp.result, brr.resp.error);
				ok = false;
			}
		}
	}
	if (!ok) return false;
	darwin_say("wcn3990: board data accepted (%u segments, %llu bytes)\n", segs, (unsigned long long)bdf_size);

	struct wlfw_cal_report_req cr = { 0 };
	int cal_legacy = 0;
	PE_parse_boot_argn("wcn3990_cal_legacy", &cal_legacy, sizeof(cal_legacy));
	/* A zero-length array still encodes its one-byte count. */
	cr.meta_data_len = 0;
	cr.tlv11_valid = cal_legacy != 0;
	struct wlfw_resp_only crr = { 0 };
	int r = wlfw_ask_on(h, "CAL_REPORT", WLFW_CAL_REPORT_REQ, 28, cal_req_ei, &cr, resp_only_ei, &crr);
	darwin_say("wcn3990: CAL_REPORT result %u error %u (ret %d)\n", crr.resp.result, crr.resp.error, r);
	return r == 0 && crr.resp.result == 0;
}

static void
wcn3990_diagnose(void)
{
	const struct darwin_board *b = darwin_board();
	int mode = 0, do_bdf = 0, do_assign = 1, do_power = 1, do_dyn = 1, use_board_handle = 0, smmu_look = 0;

	if (!b || !darwin_board_has(DARWIN_HAS_WIFI_WCN3990_SNOC)) {
		darwin_say("wcn3990: disabled: this board does not list wifi-wcn3990-snoc\n");
		return;
	}
	if (!PE_parse_boot_argn("wcn3990", &mode, sizeof(mode))) {
		return;
	}
	PE_parse_boot_argn("wcn3990_bdf", &do_bdf, sizeof(do_bdf));
	PE_parse_boot_argn("wcn3990_assign_msa", &do_assign, sizeof(do_assign));
	PE_parse_boot_argn("wcn3990_power", &do_power, sizeof(do_power));
	PE_parse_boot_argn("wcn3990_dyn_mask", &do_dyn, sizeof(do_dyn));
	PE_parse_boot_argn("wcn3990_board_client", &use_board_handle, sizeof(use_board_handle));

	uint64_t msa_base = b->wifi_snoc.msa_base;
	uint32_t msa_size = b->wifi_snoc.msa_size;

	if (mode == -1) {
		darwin_say("wcn3990: level -1 (read-only look): ICNSS %#x, MSA %#llx/%#x, SMMU %#x stream %#x mask %#x\n",
		    b->wifi_snoc.icnss, (unsigned long long)msa_base, msa_size, b->wifi_snoc.smmu, b->wifi_snoc.stream, b->wifi_snoc.stream_mask);
		darwin_say("wcn3990: rails %s %s %s %s, RF clock %s, WLAN_EN GPIO %d\n", b->wifi_snoc.supplies[0], b->wifi_snoc.supplies[1],
		    b->wifi_snoc.supplies[2], b->wifi_snoc.supplies[3], b->wifi_snoc.rf_clock, b->wifi_snoc.wlan_en_gpio);
		const struct cmd_db_header *db = (const struct cmd_db_header *)ml_io_map_wcomb(b->rpmh.cmd_db, b->rpmh.cmd_db_size);
		if (db && darwin_cmd_db_valid(db)) {
			for (int i = 0; i < 4; i++) {
				uint32_t a = darwin_cmd_db_address(db, b->rpmh.cmd_db_size, b->wifi_snoc.supplies[i]);
				darwin_say("wcn3990: cmd_db rail %s at %#x (VRM namespace %s)\n", b->wifi_snoc.supplies[i], a,
				    ((a >> 16) & 15) == 4 ? "4, ok" : "NOT VRM!");
			}
			darwin_say("wcn3990: rf clock %s at %#x\n", b->wifi_snoc.rf_clock,
			    darwin_cmd_db_address(db, b->rpmh.cmd_db_size, b->wifi_snoc.rf_clock));
		} else {
			darwin_say("wcn3990: command database invalid\n");
		}
		darwin_say("wcn3990: MPSS QRTR is %s\n", darwin_mpss_qrtr() != NULL ? "OPEN" : "not open");
		darwin_say("wcn3990: done (nothing written)\n");
		return;
	}
	(void)wcn_scm_page_ready();

	darwin_say("wcn3990: level %d: waiting for MPSS QRTR and WLFW service 0x45\n", mode);
	const struct darwin_qrtr_ops *qrtr = NULL;
	for (unsigned ms = 0; ms < 90000 && !stopping; ms += 200) {
		qrtr = darwin_mpss_qrtr();
		if (qrtr != NULL) break;
		darwin_wait_ms(200, leaving);
	}
	if (qrtr == NULL || stopping) {
		darwin_say("wcn3990: MPSS QRTR did not open in time\n");
		goto out;
	}
	if (darwin_qmi_handle_init_transport(&wlfw_qmi, 8192, &wlfw_ops, wlfw_indications, qrtr) != 0) {
		darwin_say("wcn3990: cannot initialize QMI handle on MPSS QRTR\n");
		goto out;
	}
	wlfw_handle_open = true;
	qmi_add_lookup(&wlfw_qmi, WLFW_SERVICE, 1, 0);
	for (unsigned ms = 0; ms < 30000 && !wl_server_seen && !stopping; ms += 100) {
		darwin_wait_ms(100, leaving);
	}
	if (!wl_server_seen || stopping) {
		darwin_say("wcn3990: WLFW 0x45 did not appear\n");
		goto out;
	}

	if (use_board_handle) {
		static const struct qmi_msg_handler no_handlers[] = { { 0 } };
		if (darwin_qmi_handle_init_transport(&wlfw_board_qmi, 8192, NULL, no_handlers, qrtr) != 0) {
			darwin_say("wcn3990: board-data QMI handle init failed; using main handle\n");
			use_board_handle = 0;
		} else {
			board_handle_open = true;
		}
	}

	int handoffs = 0, board_id = -1;
	uint32_t connected_node = wl_server_node, connected_port = wl_server_port;

	for (unsigned round = 0; round < 2 && !stopping; round++) {
		wl_fw_ready = false;
		wl_rejuv_seen = false;
		if (!wcn_handshake(msa_size, do_assign, &board_id)) {
			darwin_say("wcn3990: handshake failed (round %u)\n", round + 1);
			goto out;
		}
		connected_node = wl_server_node;
		connected_port = wl_server_port;
		darwin_say("wcn3990: WLFW handshake complete on node %u port %u (board_id %d)\n", connected_node, connected_port, board_id);

		if (do_bdf) {
			if (do_power && !wcn_power_on(b)) {
				darwin_say("wcn3990: powering the radio failed\n");
				goto out;
			}
			if (do_dyn) {
				struct wlfw_dyn_mask_req dm = { .mask_valid = 1, .mask = 1ull << 24 };
				struct wlfw_resp_only dr = { 0 };
				int r = wlfw_ask("DYNAMIC_FEATURE_MASK", WLFW_DYN_FEATURE_MASK_REQ, 11, dyn_mask_req_ei, &dm, resp_only_ei, &dr);
				darwin_say("wcn3990: DYNAMIC_FEATURE_MASK result %u error %u (ret %d)\n", dr.resp.result, dr.resp.error, r);
			}

			char bdf_name[64] = "bdwlan.bin";
			PE_parse_boot_argn("wcn3990_bdf_file", bdf_name, sizeof(bdf_name));
			uint64_t bdf_size = 0;
			const uint8_t *bdf = darwin_image_file("fw", bdf_name, &bdf_size, NULL);
			if (bdf == NULL || bdf_size == 0) {
				darwin_say("wcn3990: board file %s not found in FirmwarePack\n", bdf_name);
				goto out;
			}
			darwin_say("wcn3990: using FirmwarePack board file %s (%llu bytes)\n", bdf_name, (unsigned long long)bdf_size);

			struct qmi_handle *bh = &wlfw_qmi;
			if (use_board_handle) {
				/* A separate client of WLFW on the same router: IND_REGISTER with its own
				 * client_id "NOMD", then CAP, then the board data (raphael/vayu flow). */
				struct wlfw_ind_req bind = { .fw_ready_enable_valid = 1, .fw_ready_enable = 1,
				    .msa_ready_enable_valid = 1, .msa_ready_enable = 1, .pin_connect_result_enable_valid = 1, .pin_connect_result_enable = 1,
				    .client_id_valid = 1, .client_id = WLFW_BOARD_CLIENT_ID, .fw_init_done_enable_valid = 1, .fw_init_done_enable = 1 };
				struct wlfw_ind_resp bir = { 0 };
				struct wlfw_cap_resp bcap = { 0 };
				struct sockaddr_qrtr peer = { .sq_family = AF_QIPCRTR, .sq_node = wl_server_node, .sq_port = wl_server_port };
				/* connect the board handle's socket to the WLFW server */
				extern int darwin_qmi_connect(struct socket *, uint32_t, uint32_t);
				darwin_qmi_connect(wlfw_board_qmi.sock, wl_server_node, wl_server_port);
				bh = &wlfw_board_qmi;
				if (wlfw_ask_on(bh, "BOARD IND_REGISTER", WLFW_IND_REGISTER_REQ, 50, ind_req_ei, &bind, ind_resp_ei, &bir) != 0 ||
				    wlfw_ask_on(bh, "BOARD CAP", WLFW_CAP_REQ, 0, empty_req_ei, &(struct { char z; }){0}, cap_resp_ei, &bcap) != 0) {
					darwin_say("wcn3990: board-client IND_REGISTER/CAP failed\n");
					goto out;
				}
				(void)peer;
				darwin_say("wcn3990: board-client IND_REGISTER/CAP ok (board_id %#x)\n", bcap.board_info.board_id);
			}

			if (!wcn_bdf_download(bh, bdf, bdf_size)) {
				darwin_say("wcn3990: BDF/CAL download failed\n");
				goto out;
			}
			darwin_say("wcn3990: watching for FW_READY for 30 s (endpoint %u:%u)\n", connected_node, connected_port);
			for (unsigned ms = 0; ms < 30000 && !wl_fw_ready && !stopping; ms += 100) {
				if (wl_server_node != connected_node || wl_server_port != connected_port) break;
				darwin_wait_ms(100, leaving);
			}
		} else {
			darwin_say("wcn3990: observing 15 s for FW_READY without host BDF (wcn3990_bdf=1 to send one)\n");
			for (unsigned ms = 0; ms < 15000 && !wl_fw_ready && !stopping; ms += 100) {
				darwin_wait_ms(100, leaving);
			}
		}
		darwin_say("wcn3990: FW_READY %s, MSA_READY indication %s, INIT_DONE %s, rejuvenate %s\n",
		    wl_fw_ready ? "RECEIVED" : "not received", wl_msa_ready_ind ? "yes" : "no",
		    wl_init_done_ind ? "yes" : "no", wl_rejuv_seen ? "seen" : "none");

		if (wl_fw_ready) break;
		if (wl_server_seen && (wl_server_node != connected_node || wl_server_port != connected_port) && handoffs < 1 && !stopping) {
			handoffs++;
			darwin_say("wcn3990: reconnecting WLFW from %u:%u to %u:%u and re-running handshake\n",
			    connected_node, connected_port, wl_server_node, wl_server_port);
			darwin_qmi_connect(wlfw_qmi.sock, wl_server_node, wl_server_port);
			if (use_board_handle) darwin_qmi_connect(wlfw_board_qmi.sock, wl_server_node, wl_server_port);
			continue;
		}
		break;
	}

	PE_parse_boot_argn("wcn3990_smmu", &smmu_look, sizeof(smmu_look));
	if (smmu_look == 1) {
		vm_offset_t smmu = ml_io_map_unmappable(b->wifi_snoc.smmu, round_page(0x2000), VM_WIMG_IO);
		if (smmu != 0) {
			uint32_t scr0 = rd(smmu), idr0 = rd(smmu + SMMU_IDR0), idr1 = rd(smmu + SMMU_IDR1);
			uint32_t sgfsr = rd(smmu + SMMU_SGFSR), syn0 = rd(smmu + 0x50), syn1 = rd(smmu + SMMU_SGFSYNR1);
			darwin_say("wcn3990: apps SMMU (read-only) SCR0=%#x IDR0=%#x IDR1=%#x SGFSR=%#x SYN0=%#x SYN1=%#x\n",
			    scr0, idr0, idr1, sgfsr, syn0, syn1);
			ml_io_unmap(smmu, round_page(0x2000));
		}
	}

out:
	if (board_handle_open) {
		qmi_handle_release(&wlfw_board_qmi);
		board_handle_open = false;
	}
	if (wlfw_handle_open) {
		qmi_handle_release(&wlfw_qmi);
		wlfw_handle_open = false;
	}
	wcn_lx_teardown();
	darwin_say("wcn3990: done\n");
}

static void
wcn3990_thread(void *arg, __unused wait_result_t result)
{
	if (!stopping) {
		if ((intptr_t)arg == 2)
			wcn3990_start_station();
		else
			wcn3990_diagnose();
	}
	__atomic_store_n(&worker_running, false, __ATOMIC_RELEASE);
	thread_terminate(current_thread());
}

/* Both normal returns still have threads, interrupts and the MPSS transport. */
void
darwin_wifi_wcn3990_stop(void)
{
	stopping = true;
	while (__atomic_load_n(&worker_running, __ATOMIC_ACQUIRE))
		darwin_wait_ms(10, false);
	if (wcn_lx_started) {
		darwin_lx_stop();
		__atomic_store_n(&wcn_lx_started, false, __ATOMIC_RELEASE);
		/* The firmware is an MPSS protection domain. Keep its MSA and
		 * power votes until the modem has stopped accessing them. */
		(void)wcn_qdss_clock(false);
	}
}

/* A panic can arrive at any point. Use only preallocated state and MMIO. */
void
darwin_wifi_wcn3990_quiesce(void)
{
	leaving = true;
	stopping = true;
	wcn_lx_teardown();
}
void
darwin_wifi_wcn3990_init(void)
{
	int mode = 0;
	thread_t thread;

	if (!PE_parse_boot_argn("wcn3990", &mode, sizeof(mode))) {
		int wifi = 0;
		if (!darwin_board_has(DARWIN_HAS_WIFI_WCN3990_SNOC) ||
		    !PE_parse_boot_argn("wifi", &wifi, sizeof(wifi)) || wifi != 1)
			return;
		mode = 2;
	}
	if (mode == 0)
		return;
	if (!darwin_board_has(DARWIN_HAS_WIFI_WCN3990_SNOC)) {
		darwin_say("wcn3990: boot-arg wcn3990 needs wifi-wcn3990-snoc in board.dts features\n");
		return;
	}
	if (mode != -1 && mode != 1 && mode != 2) {
		darwin_say("wcn3990: unsupported mode %d\n", mode);
		return;
	}
	leaving = false;
	stopping = false;
	if (mode == 2)
		darwin_lx_net_early();
	__atomic_store_n(&worker_running, true, __ATOMIC_RELEASE);
	if (kernel_thread_start(wcn3990_thread, (void *)(intptr_t)mode, &thread) == KERN_SUCCESS)
		thread_deallocate(thread);
	else
		__atomic_store_n(&worker_running, false, __ATOMIC_RELEASE);
}
