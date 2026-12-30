/*
 * WCN3990 on ICNSS/SNOC (SM8150) platform glue for upstream Linux ath10k, on HackiOS's
 * official Wi-Fi driver object boundary (board/lx.h, board/sta.h, board/qmi.h).
 *
 * This object exports lx_prepare(), lx_start(), lx_stop() and lx_transmit() (linked into the
 * kernel by kernel/build.sh). It drives Linux's ath10k (core, ce, htt, htc, wmi,
 * mac, snoc, qmi) on FreeBSD's LinuxKPI headers and the official kernel/lx/src/lx_base.c,
 * lx_80211.c and lx_wpa.c. Once ath10k registers its mac80211 hardware, lx_station_offer()
 * attaches it to the official station boundary (sta.c, apple80211.c -> Darwin's wifid) and
 * lx_os_net_attach() makes it the radio behind en0.
 *
 * The MPSS (modem) itself is not started here: on SM8150 the Wi-Fi firmware's WLFW (QMI 0x45)
 * runs as a protection domain on MPSS (board/mpss.c, started and kept up with modem_keep=1).
 * Board supplies, clocks, the enable GPIO, TrustZone MSA ownership and the SMMU mapping of
 * both MSA and the DMA rings are done on the XNU side by board/wifi_wcn3990.c.
 */
#define LX_QMI_AS_IT_IS
#include <linux/kernel.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/clk.h>
#include <linux/regulator/consumer.h>
#include <linux/pwrseq/consumer.h>
#include <linux/remoteproc/qcom_rproc.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/soc/qcom/smem.h>
#include <linux/soc/qcom/qmi.h>
#include <net/mac80211.h>
#include <lx_os.h>
#include "lx.h"
#include "core.h"
#include "snoc.h"
#include "ce.h"
#include "htt.h"

/* Provided by the XNU side (drivers/board/wifi_wcn3990.c). */
extern int darwin_wcn3990_assign_mem(uint64_t address, uint32_t size, const uint32_t *dest_vmid, unsigned nd, uint32_t perm);
extern int darwin_wcn3990_power(bool on);
extern int darwin_wcn3990_smmu_context_setup(void);
extern int darwin_wcn3990_bind_qrtr(void);
extern bool darwin_wcn3990_stopping(void);
extern int darwin_wcn3990_resources(u32 *base, u32 *length, u64 *msa, u32 *msa_size, u32 *first_irq);
extern struct platform_driver *lx_snoc_driver(void);

static struct platform_device phone;
static struct platform_driver *registered_driver;
static struct device_node node = { .name = "wifi", .full_name = "/soc/wifi" };
static struct resource membase = { .flags = IORESOURCE_MEM };
static struct resource msa_res = { .flags = IORESOURCE_MEM };
static struct ath10k_snoc_drv_priv chip = { .hw_rev = ATH10K_HW_WCN3990, .dma_mask = DMA_BIT_MASK(35) };
static u32 first_irq;
static bool station_offered;
const void *device_get_match_data(const struct device *dev)
{
	return dev == &phone.dev ? &chip : NULL;
}

struct resource *platform_get_resource_byname(struct platform_device *p, unsigned type, const char *name)
{
	return p == &phone && type == IORESOURCE_MEM && !strcmp(name, "membase") ? &membase : NULL;
}

int platform_get_irq(struct platform_device *p, unsigned i)
{
	if (p != &phone || i >= CE_COUNT_MAX)
		return -EINVAL;
	return first_irq + i;
}

int platform_driver_register(struct platform_driver *driver)
{
	if (registered_driver)
		return -EBUSY;
	phone.name = "ath10k_snoc";
	phone.id = -1;
	phone.dev.of_node = &node;
	phone.dev.driver = &driver->driver;
	phone.dev.dma_priv = &chip;
	int error = driver->probe(&phone);
	if (!error)
		registered_driver = driver;
	return error;
}

void platform_driver_unregister(struct platform_driver *driver)
{
	if (driver && registered_driver == driver) {
		registered_driver = NULL;
		driver->remove(&phone);
		platform_set_drvdata(&phone, NULL);
	}
}
const struct property *of_find_property(const struct device_node *np, const char *name, int *length)
{
	(void)np;
	if (length) *length = 0;
	if (!strcmp(name, "qcom,no-msa-ready-indicator")) return NULL;
	if (!strcmp(name, "qcom,msa-fixed-perm")) return NULL;
	return NULL;
}

const void *of_get_property(const struct device_node *np, const char *name, int *length)
{
	const struct property *p = of_find_property(np, name, length);
	return p ? p->value : NULL;
}


int of_property_read_string(const struct device_node *np, const char *name, const char **out)
{
	(void)np; (void)name; (void)out;
	return -EINVAL;
}

int of_property_read_u32_index(const struct device_node *np, const char *name, u32 index, u32 *out)
{
	(void)np; (void)name; (void)index; (void)out;
	return -EINVAL;
}

struct device_node *of_get_child_by_name(const struct device_node *np, const char *name)
{
	(void)np; (void)name;
	return NULL; /* no "wifi-firmware" child: snoc.c sets use_tz = true */
}


int of_reserved_mem_region_to_resource(const struct device_node *np, unsigned index, struct resource *r)
{
	(void)np;
	if (index || !r) return -EINVAL;
	*r = msa_res;
	return 0;
}

void *devm_memremap(struct device *dev, unsigned long address, size_t size, unsigned long flags)
{
	extern void *lx_os_map_registers_raw(unsigned long long phys, unsigned long size);
	if (dev != &phone.dev || address != msa_res.start || size != resource_size(&msa_res))
		return ERR_PTR(-EINVAL);
	void *mapped = lx_os_map_registers_raw(address, size);
	return mapped ? mapped : ERR_PTR(-ENOMEM);
}

/* lx.c masks a line in the GIC, then invokes this callback on wifi-irq.
 * snoc.c masks the CE source until the NAPI worker has drained its ring. */
struct ce_interrupt {
	irq_handler_t handler;
	void *device;
	unsigned vector;
	bool enabled;
};
static struct ce_interrupt ce_lines[CE_COUNT_MAX];

static void ce_dispatch(void *context)
{
	struct ce_interrupt *line = context;
	if (!__atomic_load_n(&line->enabled, __ATOMIC_ACQUIRE))
		return;
	line->handler(first_irq + line->vector, line->device);
	if (__atomic_load_n(&line->enabled, __ATOMIC_ACQUIRE))
		lx_os_irq_enable(line->vector);
}

int lkpi_enable_irq(unsigned irq)
{
	unsigned index = irq - first_irq;
	if (index >= CE_COUNT_MAX || !ce_lines[index].handler)
		return -EINVAL;
	__atomic_store_n(&ce_lines[index].enabled, true, __ATOMIC_RELEASE);
	lx_os_irq_enable(index);
	return 0;
}

void lkpi_disable_irq(unsigned irq)
{
	unsigned index = irq - first_irq;
	if (index >= CE_COUNT_MAX || !ce_lines[index].handler)
		return;
	__atomic_store_n(&ce_lines[index].enabled, false, __ATOMIC_RELEASE);
	lx_os_irq_disable(index);
}

int lkpi_request_irq(struct device *dev, unsigned irq, irq_handler_t handler, irq_handler_t thread,
    unsigned long flags, const char *name, void *arg)
{
	unsigned index = irq - first_irq;
	if (index >= CE_COUNT_MAX || !handler || thread)
		return -EINVAL;
	struct ce_interrupt *line = &ce_lines[index];
	if (line->handler)
		return -EBUSY;
	line->vector = index;
	line->device = arg;
	line->handler = handler;
	int error = lx_os_irq_attach(index, ce_dispatch, line);
	if (error) {
		line->handler = NULL;
		return -error;
	}
	return (flags & IRQF_NO_AUTOEN) ? 0 : lkpi_enable_irq(irq);
}

void lkpi_free_irq(unsigned irq, void *arg)
{
	unsigned index = irq - first_irq;
	if (index < CE_COUNT_MAX && ce_lines[index].device == arg) {
		lkpi_disable_irq(irq);
		ce_lines[index].handler = NULL;
		ce_lines[index].device = NULL;
	}
}
int devm_regulator_bulk_get(struct device *dev, int count, struct regulator_bulk_data *rails)
{
	(void)dev;
	if (!rails || (count != 5 && count != 1)) return -EINVAL;
	return 0;
}

int regulator_bulk_enable(int count, struct regulator_bulk_data *rails)
{
	(void)count; (void)rails;
	return darwin_wcn3990_power(true);
}

int regulator_bulk_disable(int count, struct regulator_bulk_data *rails)
{
	(void)count; (void)rails;
	/* Keep the rails voted on between mission-mode restarts so the WLAN PD never loses its VDD. */
	return 0;
}

int devm_clk_bulk_get_optional(struct device *dev, int count, struct clk_bulk_data *clocks)
{
	(void)dev;
	if (!clocks || count != 2) return -EINVAL;
	return 0;
}

int clk_bulk_prepare_enable(int count, struct clk_bulk_data *clocks)
{
	(void)count; (void)clocks;
	return darwin_wcn3990_power(true);
}

void clk_bulk_disable_unprepare(int count, struct clk_bulk_data *clocks)
{
	(void)count; (void)clocks;
}

void *qcom_register_ssr_notifier(const char *name, struct notifier_block *nb)
{
	(void)name;
	return nb ? nb : ERR_PTR(-EINVAL);
}

int qcom_unregister_ssr_notifier(void *cookie, struct notifier_block *nb)
{
	(void)cookie; (void)nb;
	return 0;
}

void *qcom_smem_get(unsigned host, unsigned item, size_t *size)
{
	(void)host; (void)item;
	if (size) *size = 0;
	return NULL;
}

int qcom_scm_assign_mem(phys_addr_t address, size_t size, u64 *src, const struct qcom_scm_vmperm *dst, unsigned count)
{
	uint32_t vmids[3];
	u64 owners = 0;
	if (!src || !dst || !count || count > ARRAY_SIZE(vmids) || size > U32_MAX)
		return -EINVAL;
	for (unsigned i = 0; i < count; i++) {
		if (dst[i].perm != QCOM_SCM_PERM_RW || dst[i].vmid >= 64)
			return -EINVAL;
		vmids[i] = dst[i].vmid;
		owners |= BIT_ULL(vmids[i]);
	}
	int error = darwin_wcn3990_assign_mem(address, (uint32_t)size, vmids, count, QCOM_SCM_PERM_RW);
	if (!error)
		*src = owners;
	return error;
}
void *linuxkpi_dmam_alloc_coherent(struct device *dev, size_t size, dma_addr_t *handle, gfp_t flags)
{
	return linux_dma_alloc_coherent(dev, size, handle, flags);
}

struct net_device *linuxkpi_alloc_netdev(size_t size, const char *name, uint32_t type, void (*setup)(struct net_device *))
{
	struct net_device *dev = kzalloc(sizeof(*dev) + size, GFP_KERNEL);
	if (dev) {
		strlcpy(dev->name, name, sizeof(dev->name));
		if (setup) setup(dev);
	}
	return dev;
}

void linuxkpi_free_netdev(struct net_device *dev) { kfree(dev); }
void netif_threaded_enable(struct net_device *dev) { dev->threaded = 1; }

/* Device resource management. */
struct managed { struct managed *next; void (*release)(struct device *, void *); size_t size; uint8_t data[]; };
static struct managed *managed;
void *lkpi_devres_alloc(void (*release)(struct device *, void *), size_t size, gfp_t flags)
{
	struct managed *m = kzalloc(sizeof(*m) + size, flags);
	if (!m) return NULL;
	m->release = release;
	m->size = size;
	return m->data;
}

void lkpi_devres_add(struct device *dev, void *p)
{
	(void)dev;
	struct managed *m = container_of(p, struct managed, data);
	m->next = managed;
	managed = m;
}

void lkpi_devm_kmalloc_release(struct device *dev, void *p) { (void)dev; (void)p; }
static void managed_free(void)
{
	while (managed) {
		struct managed *m = managed;
		managed = m->next;
		m->release(&phone.dev, m->data);
		kfree(m);
	}
}

/* A single SNOC NAPI instance. An interrupt during poll sets pending again.
 * The same lock serializes scheduling, taking a reference and disabling NAPI. */
static struct {
	struct napi_struct *instance;
	bool enabled;
	bool pending;
	bool busy;
	bool running;
	bool exiting;
} rx;

static void napi_worker(void *unused)
{
	lx_os_lock();
	while (!rx.exiting) {
		if (!rx.pending) {
			lx_os_sleep(&rx.pending, 0);
			continue;
		}
		struct napi_struct *napi = rx.instance;
		rx.pending = false;
		rx.busy = true;
		lx_os_unlock();
		int done = napi->poll(napi, napi->budget);
		lx_os_lock();
		if (rx.enabled && done >= napi->budget)
			rx.pending = true;
		rx.busy = false;
		lx_os_wakeup(&rx.busy);
	}
	rx.running = false;
	lx_os_wakeup(&rx.running);
	lx_os_unlock();
}

void linuxkpi_netif_napi_add(struct net_device *dev, struct napi_struct *napi, int (*poll)(struct napi_struct *, int))
{
	napi->dev = dev;
	napi->poll = poll;
	napi->budget = 64;
	lx_os_lock();
	rx.instance = napi;
	lx_os_unlock();
}

void linuxkpi_napi_synchronize(struct napi_struct *napi)
{
	lx_os_lock();
	while (rx.instance == napi && (rx.busy || rx.pending))
		lx_os_sleep(&rx.busy, 0);
	lx_os_unlock();
}

void linuxkpi_napi_disable(struct napi_struct *napi)
{
	lx_os_lock();
	if (rx.instance == napi) {
		rx.enabled = false;
		rx.pending = false;
		while (rx.busy)
			lx_os_sleep(&rx.busy, 0);
		lx_os_wakeup(&rx.busy);
	}
	lx_os_unlock();
}

void linuxkpi_napi_enable(struct napi_struct *napi)
{
	lx_os_lock();
	rx.enabled = rx.instance == napi && !rx.exiting;
	lx_os_unlock();
}

void linuxkpi_netif_napi_del(struct napi_struct *napi)
{
	linuxkpi_napi_disable(napi);
	lx_os_lock();
	if (rx.instance == napi)
		rx.instance = NULL;
	lx_os_unlock();
}

bool linuxkpi_napi_schedule(struct napi_struct *napi)
{
	lx_os_lock();
	bool schedule = rx.enabled && rx.instance == napi && !rx.pending;
	if (schedule) {
		rx.pending = true;
		lx_os_wakeup(&rx.pending);
	}
	lx_os_unlock();
	return schedule;
}

/* SNOC calls complete inside poll. The worker releases its reference only
 * after poll returns, even when an interrupt races this completion. */
bool linuxkpi_napi_complete(struct napi_struct *napi)
{
	lx_os_lock();
	bool drained = rx.instance == napi && !rx.pending;
	lx_os_unlock();
	return drained;
}
/* This stack sends through ops->tx; it has no mac80211 TX queues. */
void linuxkpi_ieee80211_txq_schedule_start(struct ieee80211_hw *hw, uint8_t ac) { (void)hw; (void)ac; }
struct ieee80211_txq *linuxkpi_ieee80211_next_txq(struct ieee80211_hw *hw, uint8_t ac) { (void)hw; (void)ac; return NULL; }
void linuxkpi_ieee80211_schedule_txq(struct ieee80211_hw *hw, struct ieee80211_txq *q, bool without) { (void)hw; (void)q; (void)without; }
struct sk_buff *linuxkpi_ieee80211_tx_dequeue(struct ieee80211_hw *hw, struct ieee80211_txq *q) { (void)hw; (void)q; return NULL; }
void linuxkpi_ieee80211_txq_get_depth(struct ieee80211_txq *q, unsigned long *frames, unsigned long *bytes) { if (frames) *frames = 0; if (bytes) *bytes = 0; }
void linuxkpi_ieee80211_stop_queue(struct ieee80211_hw *hw, int q) { (void)q; ieee80211_stop_queues(hw); }
void linuxkpi_ieee80211_wake_queue(struct ieee80211_hw *hw, int q) { (void)q; ieee80211_wake_queues(hw); }
uint8_t linuxkpi_ieee80211_get_tid(struct ieee80211_hdr *hdr, bool nonqos) { (void)nonqos; return ieee80211_is_data_qos(hdr->frame_control) ? *ieee80211_get_qos_ctl(hdr) & 15 : 0; }
uint32_t linuxkpi_cfg80211_calculate_bitrate(struct rate_info *r) { return r->legacy; }
struct linuxkpi_ieee80211_regdomain *lkpi_get_linuxkpi_ieee80211_regdomain(size_t n)
{
	return kzalloc(sizeof(struct linuxkpi_ieee80211_regdomain) + n * sizeof(struct ieee80211_reg_rule), GFP_KERNEL);
}
int linuxkpi_device_get_mac_address(struct device *dev, char *address) { return lx_os_radio_address((void *)address) ? 0 : -ENOENT; }

struct sk_buff *linuxkpi_skb_copy(const struct sk_buff *skb, gfp_t flags)
{
	struct sk_buff *copy = dev_alloc_skb(skb_headroom(skb) + skb->len);
	if (!copy) return NULL;
	skb_reserve(copy, skb_headroom(skb));
	skb_put_data(copy, skb->data, skb->len);
	memcpy(copy->cb, skb->cb, sizeof(copy->cb));
	copy->priority = skb->priority;
	copy->protocol = skb->protocol;
	return copy;
}

const u8 rfc1042_header[] = { 0xaa, 0xaa, 3, 0, 0, 0 };
void nanouptime(struct timespec *t) { unsigned long long now = lx_os_nanoseconds(); t->tv_sec = now / 1000000000; t->tv_nsec = now % 1000000000; }
void DELAY(int us) { if (us > 0) lx_pause_ms((us + 999) / 1000); }
int pause_sbt(const char *name, sbintime_t sbt, sbintime_t precision, int flags) { (void)name; (void)precision; (void)flags; if (sbt > 0) lx_pause_ms((unsigned)(((uint64_t)sbt * 1000) >> 32)); return 0; }
int eventratecheck(struct timeval *last, int *count, int max)
{
	unsigned long long now = lx_os_nanoseconds() / 1000000000;
	if ((unsigned long long)last->tv_sec != now) { last->tv_sec = now; *count = 0; }
	return max < 0 || (*count)++ < max;
}
int device_printf(device_t dev, const char *fmt, ...)
{
	char line[400]; va_list ap; va_start(ap, fmt);
	int n;
	(void)dev;
	if (!strcmp(fmt, "%pV")) { struct va_format *v = va_arg(ap, struct va_format *); n = vsnprintf(line, sizeof(line), v->fmt, *v->va); }
	else n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap); lx_os_tell(line); lx_os_tell("\n"); return n;
}
int lkpi_hex_dump_to_buffer(const void *buf, size_t len, int rows, int group, char *line, size_t size, bool ascii)
{
	size_t at = 0; const u8 *p = buf;
	(void)rows; (void)group; (void)ascii;
	for (size_t i = 0; i < len && i < 32 && at + 4 < size; i++) at += snprintf(line + at, size - at, "%02x ", p[i]);
	if (size) line[at] = 0;
	return (int)at;
}

int lx_prepare(void)
{
	return 0; /* The DMA pool is allocated after the ICNSS context is active. */
}

int lx_start(void)
{
	u32 base, length, msa_size;
	u64 msa;

	int err = darwin_wcn3990_resources(&base, &length, &msa, &msa_size, &first_irq);
	if (err)
		return err;
	membase.start = base;
	membase.end = (u64)base + length - 1;
	msa_res.start = msa;
	msa_res.end = msa + msa_size - 1;
	chip.msa_size = msa_size;
	ath10k_frame_mode = ATH10K_HW_TXRX_ETHERNET;
	/* Per-packet SNOC tracing wraps the loader's log ring in seconds once en0 is up. */
	ath10k_debug_mask = ATH10K_DBG_QMI | ATH10K_DBG_BOOT;
	err = darwin_wcn3990_bind_qrtr();
	if (!err)
		err = darwin_wcn3990_smmu_context_setup();
	if (!err)
		err = lx_base_init();
	if (!err)
		err = lx_pool_init();
	if (err)
		return err;

	rx.exiting = false;
	err = lx_os_thread("ath10k-napi", napi_worker, NULL);
	if (err)
		return err;
	rx.running = true;
	err = platform_driver_register(lx_snoc_driver());
	if (err) {
		lx_tell("ath10k-wcn3990: SNOC probe failed (%d)\n", err);
		return -err;
	}

	struct ath10k *ar = platform_get_drvdata(&phone);
	u64 deadline = lx_os_nanoseconds() + 45000000000ull;
	while (!test_bit(ATH10K_FLAG_CORE_REGISTERED, &ar->dev_flags)) {
		if (darwin_wcn3990_stopping())
			return EINTR;
		if (lx_os_nanoseconds() >= deadline) {
			lx_tell("ath10k-wcn3990: registration timed out after 45 s\n");
			return ETIMEDOUT;
		}
		lx_pause_ms(10);
	}
	if (lx_os_option("wifi_scan")) {
		err = lx_station_scan();
		lx_tell("ath10k-wcn3990: passive scan returned %d\n", err);
		if (err || darwin_wcn3990_stopping())
			return err ? err : EINTR;
	}
	err = lx_station_offer();
	if (!err) {
		__atomic_store_n(&station_offered, true, __ATOMIC_RELEASE);
		lx_tell("ath10k-wcn3990: station attached to Darwin (wifid / en0)\n");
	}
	return err;
}

void lx_stop(void)
{
	if (__atomic_exchange_n(&station_offered, false, __ATOMIC_ACQ_REL)) {
		lx_station_withdraw();
		lx_station_leave();
	}
	platform_driver_unregister(registered_driver);
	lx_os_irq_detach_all();
	memset(ce_lines, 0, sizeof(ce_lines));
	lx_os_lock();
	rx.exiting = true;
	lx_os_wakeup(&rx.pending);
	while (rx.running)
		lx_os_sleep(&rx.running, 0);
	lx_os_unlock();
	managed_free();
}

int lx_transmit(const unsigned char *frame, unsigned long length)
{
	if (!__atomic_load_n(&station_offered, __ATOMIC_ACQUIRE))
		return ENXIO;
	return lx_station_send(frame, length);
}
int linux_dma_tag_init(struct device *dev, u64 mask) { (void)dev; (void)mask; return 0; }
int linux_dma_tag_init_coherent(struct device *dev, u64 mask) { (void)dev; (void)mask; return 0; }
int lx_qmi_send_request(struct qmi_handle *qmi, struct sockaddr_qrtr *sq, struct qmi_txn *txn, int msg_id,
    size_t largest, const struct qmi_elem_info *ei, const void *structure)
{
	return qmi_send_request(qmi, sq, txn, msg_id, largest, ei, structure);
}

void lx_printk_log(const char *fmt, ...)
{
	char line[400];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	/* Skip the KERN_* control byte sequence (e.g. "\x01""3"). */
	const char *p = line;
	if ((unsigned char)p[0] == 0x01 && p[1]) p += 2;
	lx_os_tell(p);
}
