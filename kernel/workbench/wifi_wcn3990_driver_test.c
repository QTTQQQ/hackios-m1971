/*
 * Host test for drivers/board/wifi_wcn3990.c: entry guards and that the -1 look writes nothing.
 * One scenario a process:
 *
 *   wifi_wcn3990_driver_test SCENARIO
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>

#include "fakekernel.h"
#include "board/board.h"
extern char log_text[];

extern bool logged(const char *text);
extern unsigned fake_threads_started, fake_threads_released;

static struct darwin_board model_board;
static unsigned scm_calls, allocated_bytes;
static unsigned char cmd_db_mem[0x20000];

const struct darwin_board *darwin_board(void) { return &model_board; }
bool darwin_board_has(uint32_t feature) { return (model_board.features & feature) != 0; }
const struct darwin_qrtr_ops *darwin_mpss_qrtr(void) { return NULL; }
bool darwin_mpss_service_present(unsigned service __unused) { return false; }
const uint8_t *darwin_image_file(const char *dir, const char *name, uint64_t *size, int *disk) {
	(void)dir; (void)name; (void)size; (void)disk; return NULL;
}
uint64_t kvtophys(vm_offset_t va) { return va; }
static unsigned char tlmm_mem[0x100000];
vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size) { (void)size; return phys == 0x13900000u ? (vm_offset_t)tlmm_mem : phys; }
#define VM_WIMG_IO 2
vm_offset_t ml_io_map_unmappable(vm_offset_t phys, vm_size_t size, unsigned int flags)
{
	return ml_io_map(phys, size);
}
void ml_io_unmap(vm_offset_t address, vm_size_t size) { (void)address; (void)size; }
bool darwin_mpss_qmp_send(const char *text) { (void)text; return true; }
int darwin_lx_start(void) { return -1; }
void darwin_lx_stop(void) {}
static unsigned early_calls;
void darwin_lx_net_early(void) { early_calls++; }
void darwin_wifi_join_given(uint64_t began __unused) {}
lck_mtx_t darwin_smmu_lock = { PTHREAD_MUTEX_INITIALIZER };
void darwin_qmi_set_transport(const struct darwin_qrtr_ops *ops) { (void)ops; }
void darwin_rpmh_lock(void) {}
void darwin_rpmh_unlock(void) {}

vm_offset_t ml_io_map_wcomb(vm_offset_t phys, vm_size_t size) { (void)size; return phys == 0x10000000u ? (vm_offset_t)cmd_db_mem : 0; }
int kmem_alloc(void *map, vm_offset_t *addr, vm_size_t size, int flags, int tag) {
	(void)map; (void)flags; (void)tag; void *p = calloc(1, size); allocated_bytes += (unsigned)size; *addr = (vm_offset_t)p; return p ? 0 : -1;
}
void kmem_free(void *map, vm_offset_t addr, vm_size_t size) { (void)map; (void)size; free((void *)addr); }


#include <sys/board/qmi.h>
extern int darwin_qmi_connect(struct socket *sock, uint32_t node, uint32_t port);
int darwin_qmi_connect(struct socket *sock, uint32_t node, uint32_t port) { (void)sock; (void)node; (void)port; return 0; }
int darwin_qmi_handle_init_transport(struct qmi_handle *qmi, size_t largest, const struct qmi_ops *ops, const struct qmi_msg_handler *handlers, const struct darwin_qrtr_ops *transport) { (void)qmi; (void)largest; (void)ops; (void)handlers; (void)transport; return -ENXIO; }
int qmi_add_lookup(struct qmi_handle *qmi, unsigned int service, unsigned int version, unsigned int instance) { (void)qmi; (void)service; (void)version; (void)instance; return 0; }
void qmi_handle_release(struct qmi_handle *qmi) { (void)qmi; }
int qmi_txn_init(struct qmi_handle *qmi, struct qmi_txn *txn, const struct qmi_elem_info *ei, void *structure) { (void)qmi; (void)txn; (void)ei; (void)structure; return -1; }
int qmi_send_request(struct qmi_handle *qmi, struct sockaddr_qrtr *sq, struct qmi_txn *txn, int msg_id, size_t largest, const struct qmi_elem_info *ei, const void *structure) { (void)qmi; (void)sq; (void)txn; (void)msg_id; (void)largest; (void)ei; (void)structure; return -1; }
void qmi_txn_cancel(struct qmi_txn *txn) { (void)txn; }
int darwin_qmi_txn_wait_ms(struct qmi_txn *txn, uint64_t milliseconds) { (void)txn; (void)milliseconds; return -1; }
#include "board/wifi_wcn3990.c"

#define CHECK(cond, ...) do { if (!(cond)) { fprintf(stderr, "FAIL %d: ", __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } } while (0)

static void init_model(uint32_t features) {
	memset(&model_board, 0, sizeof(model_board));
	model_board.name = "model";
	model_board.features = features;
	model_board.rpmh.cmd_db = 0x10000000u;
	model_board.rpmh.cmd_db_size = 0x10000u;
	model_board.wifi_snoc.icnss = 0x18800000u;
	model_board.wifi_snoc.stream = 0x640u;
	model_board.wifi_snoc.stream_mask = 1;
	model_board.wifi_snoc.msa_base = 0x8bc00000u;
	model_board.wifi_snoc.msa_size = 0x180000u;
	model_board.wifi_snoc.supplies[0] = "ldoa1";
	model_board.wifi_snoc.supplies[1] = "ldoa7";
	model_board.wifi_snoc.supplies[2] = "ldoc2";
	model_board.wifi_snoc.supplies[3] = "ldoc11";
	model_board.wifi_snoc.supply_mv[0] = 752;
	model_board.wifi_snoc.supply_mv[1] = 1800;
	model_board.wifi_snoc.supply_mv[2] = 1304;
	model_board.wifi_snoc.supply_mv[3] = 3312;
	model_board.wifi_snoc.rf_clock = "rfclka2";
	model_board.wifi_snoc.wlan_en_gpio = 169;
	model_board.wifi_snoc.wlan_en_tlmm_offset = 0x900000u;
}

static void wait_done(void) {
	for (unsigned i = 0; i < 500 && !logged("wcn3990: done"); i++) usleep(10000);
}

static void scenario_no_boot_arg(void) {
	init_model(DARWIN_HAS_WIFI_WCN3990_SNOC);
	boot_args = "";
	darwin_wifi_wcn3990_init();
	usleep(50000);
	CHECK(!logged("wcn3990:"), "nothing said without wcn3990= (%s)", log_text);
	CHECK(fake_threads_started == 0, "no thread started");
}

static void scenario_not_listed(void) {
	init_model(0);
	boot_args = "wcn3990=1";
	darwin_wifi_wcn3990_init();
	usleep(50000);
	CHECK(logged("needs wifi-wcn3990-snoc in board.dts"), "refusal said (%s)", log_text);
	CHECK(fake_threads_started == 0, "no thread started when feature is absent");
}

static void scenario_look_read_only(void) {
	memset(cmd_db_mem, 0, sizeof(cmd_db_mem));
	cmd_db_mem[0] = 0xdb; cmd_db_mem[1] = 0x30; cmd_db_mem[2] = 0x03; cmd_db_mem[3] = 0x0c;
	init_model(DARWIN_HAS_WIFI_WCN3990_SNOC);
	boot_args = "wcn3990=-1";
	darwin_wifi_wcn3990_init();
	wait_done();
	CHECK(logged("level -1 (read-only look)"), "the level said: %s", log_text);
	CHECK(logged("wcn3990: done (nothing written)"), "ended cleanly: %s", log_text);
	CHECK(scm_calls == 0, "no TrustZone calls in a read-only look");
	CHECK(allocated_bytes == 0, "no memory allocated for a read-only look");
}

static void scenario_wifi_boot_arg(void) {
	init_model(DARWIN_HAS_WIFI_WCN3990_SNOC);
	boot_args = "wifi=1 wcn3990=0";
	darwin_wifi_wcn3990_init();
	CHECK(!early_calls && !fake_threads_started, "explicit disable takes precedence");
	boot_args = "wifi=1";
	darwin_wifi_wcn3990_init();
	CHECK(early_calls == 1 && fake_threads_started == 1, "publish en0 before the MPSS worker");
	darwin_wifi_wcn3990_stop();
	CHECK(!worker_running && !allocated_bytes, "stop while waiting for MPSS");
}

static void scenario_firmware_metadata(void) {
	const void *data = NULL;
	unsigned long size = 0;
	const uint8_t *meta = NULL;
	uint32_t features, wmi, htt;

	CHECK(darwin_wcn3990_firmware_file("firmware-5.bin", &data, &size) == 0, "firmware metadata is served");
	CHECK(data != NULL && size == 48, "the metadata is 48 bytes (%lu)", size);
	meta = data;
	memcpy(&features, meta + 20, sizeof(features));
	memcpy(&wmi, meta + 32, sizeof(wmi));
	memcpy(&htt, meta + 44, sizeof(htt));
	CHECK(features == 0x000c0040u, "WOWLAN, MGMT_TX_BY_REF and NON_BMI are advertised (%#x)", features);
	CHECK(wmi == 4 && htt == 3, "WMI 4 (TLV) and HTT 3 (TLV) (%u, %u)", wmi, htt);
}

int main(int argc, char **argv) {
	if (argc == 1) {
		puts("no_boot_arg\nnot_listed\nlook_read_only\nwifi_boot_arg\nfirmware_metadata");
		return 0;
	}
	if (argc != 2) return 2;
	if (!strcmp(argv[1], "no_boot_arg")) scenario_no_boot_arg();
	else if (!strcmp(argv[1], "not_listed")) scenario_not_listed();
	else if (!strcmp(argv[1], "look_read_only")) scenario_look_read_only();
	else if (!strcmp(argv[1], "wifi_boot_arg")) scenario_wifi_boot_arg();
	else if (!strcmp(argv[1], "firmware_metadata")) scenario_firmware_metadata();
	else return 2;
	printf("ok %s\n", argv[1]);
	return 0;
}




