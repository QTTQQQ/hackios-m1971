/*
 * External QCA6390 Wi-Fi radio on PCIe RC0 of the Meizu 16s (M1971, SM8150).
 *
 * M1971 uses QCA6390 on PCIe root complex 0 (live FDT: "qcom,cnss-qca6390" with
 * qcom,wlan-rc-num = 0, wlan-en-gpio GPIO169; RC node qcom,pcie@1c00000, compatible
 * "qcom,pci-msm", vendor driver drivers/pci/host/pci-msm.c):
 *   - PARF 0x1c00000, PHY 0x1c06000, dm_core (DBI) 0x60000000, elbi 0x60000f20,
 *     iatu 0x60001000, conf (ECAM via iATU0) 0x60100000 (1 MiB).
 *   - PERST GPIO35 (active low), CLKREQ GPIO36 (pci_e0 function 1), WAKE GPIO37,
 *     WLAN_EN GPIO169.
 *   - PCIe0 RC supplies from live FDT phandles of qcom,pcie@1c00000:
 *       vreg-1.8-supply  = pm8150l_l3  (RPMh ldoc3, 1200 mV NLDO, SPMI sid5 pid0x02 = 0x542)
 *       vreg-0.9-supply  = pm8150_l5   (RPMh ldoa5,  880 mV NLDO, SPMI sid1 pid0x05 = 0x144)
 *       vreg-cx-supply   = pm8150l_s6_level (RPMh ARC cx.lvl, level NOM = 257)
 *       gdsc-vdd-supply  = pcie_0_gdsc (GCC 0x6b004)
 *   - QCA6390 chip supplies from icnss_vreg_info[] in drivers/soc/qcom/icnss.c:
 *       vdd-cx-mx     = ldoa1   752 mV (SPMI 0x140)
 *       vdd-1.8-xo    = ldoa7  1800 mV (SPMI 0x146)
 *       vdd-1.3-rfa   = ldoc2  1304 mV (SPMI 0x541)
 *       vdd-3.3-ch0   = ldoc11 3000 mV (DT init 3000000 uV, SPMI 0x54a)
 *   - Note: ldoc3 is an NLDO at 1200 mV (physical 0x542), NOT 1800 mV on 0x543
 *     (0x543 is ldoc4). Writing 1800 mV to ldoc3 was what RPMh VRM refused.
 *
 * Boot arguments (isolated diagnostics; they clean up everything they turn on):
 *   wifi_pcie=1  read-only survey (writes nothing).
 *   wifi_pcie=2  powers the rails via darwin_vreg (board/rpmh.h slot set), GCC GDSC/clocks,
 *                PHY sequence, PARF/iATU0 link training (pci-msm.c sequence), reads RC and
 *                bus-1..3 ECAM config space, then restores everything and returns.
 */
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>

#include "kernel.h"
#include <mach/vm_param.h>

#include "board.h"
#include "log.h"
#define DARWIN_MMIO_SYNC
#include "mmio.h"
#include "time.h"
#include "qcom_cc.h"
#include "qcom_vreg.h"

#define GCC_SIZE        0x100000UL
#define PARF_SIZE       0x4000UL
#define PHY_SIZE        0x1000UL
#define DBI_SIZE        0x100000UL
#define ELBI_SIZE       0x1000UL
#define IATU_SIZE       0x1000UL
#define ECAM_SIZE       0x100000UL

/* PARF offsets (pci-msm.c for this generation) */
#define PARF_SYS_CTRL               0x000
#define PARF_PM_CTRL                0x020
#define PARF_PHY_CTRL               0x040
#define PARF_MHI_CLOCK_RESET_CTRL   0x174
#define PARF_AXI_MSTR_WR_ADDR_HALT  0x1a8
#define PARF_LTSSM                  0x1b0
#define PARF_SLV_ADDR_SPACE_SIZE    0x358
#define PARF_DBI_BASE_ADDR          0x350
#define PARF_DEVICE_TYPE            0x1000
#define ELBI_SYS_STTS               0x08
#define ELBI_SYS_STTS_LINK_UP       0x400

/* DWC core registers */
#define DBI_CMD_STATUS              0x004
#define DBI_LNKCAP                  0x07c
#define DBI_LNKCTLSTS               0x080
#define DBI_AUX_CLK_FREQ            0xb40
#define DBI_ACK_F_ASPM_CTRL         0x70c
#define DBI_GEN3_GEN2_CTRL          0x80c
#define DBI_GEN3_SPCIE_CAP          0x154
#define DBI_GEN3_RELATED            0x890
#define DBI_GEN3_EQ_CONTROL         0x8a8
#define DBI_GEN3_MISC_CONTROL       0x8bc

/* iATU region 0 register offsets in the standalone iATU window (0x60001000) */
#define IATU_CTRL1                  0x000
#define IATU_CTRL2                  0x004
#define IATU_LBAR                   0x008
#define IATU_UBAR                   0x00c
#define IATU_LAR                    0x010
#define IATU_LTAR                   0x014
#define IATU_UTAR                   0x018
#define IATU_TYPE_CFG0              0x04

static vm_offset_t pcie_gcc, pcie_parfi, pcie_phyi, pcie_dbi, pcie_elbi, pcie_iatu, pcie_conf, pcie_tlmm;
#define DARWIN_TLMM pcie_tlmm
#include "tlmm.h"

static struct darwin_cc gcc_cc = { .name = "gcc-pcie0" };
static struct darwin_cc_journal gcc_journal;

struct pcie_rail {
	const char *rpmh_name;
	uint32_t mv;
	uint16_t spmi_id;
	bool was_on;            /* observed already enabled on SPMI before our vote */
	struct darwin_vreg vreg;
};

/* RPMh VRM supplies: PCIe0 DT rails plus icnss chip rails. ldoc3 = 1200 mV NLDO at 0x542. */
static struct pcie_rail rails[] = {
	{ "ldoc3",  1200, 0x542, false, { 0 } },
	{ "ldoa5",   880, 0x144, false, { 0 } },
	{ "ldoa1",   752, 0x140, false, { 0 } },
	{ "ldoa7",  1800, 0x146, false, { 0 } },
	{ "ldoc2",  1304, 0x541, false, { 0 } },
	{ "ldoc11", 3104, 0x54a, false, { 0 } },
};
#define RAIL_COUNT (sizeof(rails) / sizeof(rails[0]))

static struct darwin_vreg cx_rail = { .name = "cx.lvl", .kind = CMD_DB_ARC };
static struct darwin_vreg xo_rail = { .name = "xo.lvl", .kind = CMD_DB_ARC };

static struct saved_gpio {
	uint32_t pin, cfg, io;
} saved_gpios[8];
static unsigned saved_gpios_count;
static bool rails_voted_on;

struct phy_reg_val {
	uint16_t offset;
	uint8_t value;
	uint8_t pad;
};
extern void darwin_spmi_lock(void);
extern void darwin_spmi_unlock(void);

static const struct phy_reg_val pcie0_phy_seq[] = {
    { 0x840, 0x03, 0 },
    { 0x094, 0x08, 0 },
    { 0x154, 0x34, 0 },
    { 0x16c, 0x08, 0 },
    { 0x058, 0x0f, 0 },
    { 0x0a4, 0x42, 0 },
    { 0x110, 0x24, 0 },
    { 0x11c, 0x03, 0 },
    { 0x118, 0xb4, 0 },
    { 0x10c, 0x02, 0 },
    { 0x1bc, 0x11, 0 },
    { 0x0bc, 0x82, 0 },
    { 0x0d4, 0x03, 0 },
    { 0x0d0, 0x55, 0 },
    { 0x0cc, 0x55, 0 },
    { 0x0b0, 0x1a, 0 },
    { 0x0ac, 0x0a, 0 },
    { 0x0c4, 0x68, 0 },
    { 0x0e0, 0x02, 0 },
    { 0x0dc, 0xaa, 0 },
    { 0x0d8, 0xab, 0 },
    { 0x0b8, 0x34, 0 },
    { 0x0b4, 0x14, 0 },
    { 0x158, 0x01, 0 },
    { 0x074, 0x06, 0 },
    { 0x07c, 0x16, 0 },
    { 0x084, 0x36, 0 },
    { 0x078, 0x06, 0 },
    { 0x080, 0x16, 0 },
    { 0x088, 0x36, 0 },
    { 0x1b0, 0x1e, 0 },
    { 0x1ac, 0xb9, 0 },
    { 0x1b8, 0x18, 0 },
    { 0x1b4, 0x94, 0 },
    { 0x050, 0x07, 0 },
    { 0x010, 0x00, 0 },
    { 0x01c, 0x31, 0 },
    { 0x020, 0x01, 0 },
    { 0x024, 0xde, 0 },
    { 0x028, 0x07, 0 },
    { 0x030, 0x4c, 0 },
    { 0x034, 0x06, 0 },
    { 0x29c, 0x12, 0 },
    { 0x284, 0x35, 0 },
    { 0x23c, 0x11, 0 },
    { 0x51c, 0x03, 0 },
    { 0x518, 0x1c, 0 },
    { 0x524, 0x1e, 0 },
    { 0x4e8, 0x00, 0 },
    { 0x4ec, 0x0e, 0 },
    { 0x4f0, 0x4a, 0 },
    { 0x4f4, 0x0f, 0 },
    { 0x5b4, 0x04, 0 },
    { 0x434, 0x7f, 0 },
    { 0x444, 0x70, 0 },
    { 0x510, 0x17, 0 },
    { 0x4d4, 0x54, 0 },
    { 0x4d8, 0x07, 0 },
    { 0x598, 0xd4, 0 },
    { 0x59c, 0x54, 0 },
    { 0x5a0, 0xdb, 0 },
    { 0x5a4, 0x3b, 0 },
    { 0x5a8, 0x31, 0 },
    { 0x584, 0x24, 0 },
    { 0x588, 0xe4, 0 },
    { 0x58c, 0xec, 0 },
    { 0x590, 0x3b, 0 },
    { 0x594, 0x36, 0 },
    { 0x570, 0xff, 0 },
    { 0x574, 0xff, 0 },
    { 0x578, 0xff, 0 },
    { 0x57c, 0x7f, 0 },
    { 0x580, 0x66, 0 },
    { 0x4fc, 0x00, 0 },
    { 0x4f8, 0xc0, 0 },
    { 0x460, 0x30, 0 },
    { 0x464, 0xc0, 0 },
    { 0x5bc, 0x0c, 0 },
    { 0x4dc, 0x0d, 0 },
    { 0x408, 0x0c, 0 },
    { 0x414, 0x03, 0 },
    { 0x9a4, 0x01, 0 },
    { 0xc90, 0x00, 0 },
    { 0xc40, 0x01, 0 },
    { 0xc48, 0x01, 0 },
    { 0xc50, 0x00, 0 },
    { 0xcbc, 0x00, 0 },
    { 0xce0, 0x58, 0 },
    { 0x048, 0x90, 0 },
    { 0xc1c, 0xc1, 0 },
    { 0x988, 0x88, 0 },
    { 0x998, 0x0b, 0 },
    { 0x8dc, 0x0d, 0 },
    { 0x9ec, 0x01, 0 },
    { 0x800, 0x00, 0 },
    { 0x844, 0x03, 0 },
};

static bool
spmi_map_obs(struct darwin_spmi *arb)
{
	arb->core = ml_io_map(darwin_board()->spmi.core, 0x1000UL);
	arb->system = darwin_board()->spmi.ee;
	return arb->core && darwin_spmi_map(arb);
}

/* Read one PMIC LDO's enable register via observer channel. Returns 1 on, 0 off, -1 unknown. */
static int
spmi_ldo_enabled(uint16_t id)
{
	struct darwin_spmi arb = { 0 };
	uint8_t en = 0;

	if (!spmi_map_obs(&arb)) {
		return -1;
	}
	int ch = darwin_spmi_find(&arb, id, NULL);

	if (ch < 0) {
		return -1;
	}
	darwin_spmi_lock();
	const char *p = darwin_spmi_read(darwin_spmi_observer(&arb, (uint32_t)ch), PMIC_VREG_ENABLE, &en, 1);

	darwin_spmi_unlock();
	return p != NULL ? -1 : ((en & PMIC_VREG_ON) ? 1 : 0);
}

static void
print_pins(void)
{
	static const unsigned pins[] = { 35, 36, 37, 169 };
	static const char *const names[] = { "PERST(35)", "CLKREQ(36)", "WAKE(37)", "WLAN_EN(169)" };

	for (unsigned i = 0; i < 4; i++) {
		darwin_say("wifi_pcie: pin %s cfg %#x io %#x level %d\n", names[i],
		    rd(GPIO_CFG(pins[i])), rd(GPIO_IO(pins[i])), gpio_get(pins[i]));
	}
}

static void
save_gpio(unsigned pin)
{
	for (unsigned i = 0; i < saved_gpios_count; i++) {
		if (saved_gpios[i].pin == pin) {
			return;
		}
	}
	if (saved_gpios_count < sizeof(saved_gpios) / sizeof(saved_gpios[0])) {
		saved_gpios[saved_gpios_count].pin = pin;
		saved_gpios[saved_gpios_count].cfg = rd(GPIO_CFG(pin));
		saved_gpios[saved_gpios_count].io = rd(GPIO_IO(pin));
		saved_gpios_count++;
	}
}

static void
restore_gpios(void)
{
	while (saved_gpios_count != 0) {
		struct saved_gpio *g = &saved_gpios[--saved_gpios_count];

		wr(GPIO_IO(g->pin), g->io & 2);
		wr(GPIO_CFG(g->pin), g->cfg);
	}
}

/* Build one atomic RPMh request for all VRM rails + CX ARC and send it via darwin_vreg_send. */
static bool
send_req(struct darwin_vreg_request *req)
{
	vm_offset_t rsc = ml_io_map(darwin_board()->rpmh.rsc, 0x10000UL);
	const char *problem;

	if (req->refused || req->count == 0 || req->count > RPMH_MOST_COMMANDS) {
		darwin_say("wifi_pcie: local RPMh request invalid (count %u, refused %d)\n", req->count, req->refused);
		return false;
	}
	darwin_rpmh_lock();
	problem = darwin_vreg_send(rsc, darwin_board()->rpmh.tcs_offset, req);
	darwin_rpmh_unlock();
	if (problem != NULL) {
		darwin_say("wifi_pcie: RPMh batch problem: %s\n", problem);
		return false;
	}
	return true;
}

/* Rails in two batches so no TCS request exceeds 16 commands. */
static bool
rails_vote(bool on)
{
	const struct cmd_db_header *db;
	uint32_t db_size = darwin_board()->rpmh.cmd_db_size;
	struct darwin_vreg_request r1 = { 0 }, r2 = { 0 };

	if (!darwin_board()->rpmh.cmd_db || !db_size) {
		return false;
	}
	db = (const struct cmd_db_header *)ml_io_map_wcomb(darwin_board()->rpmh.cmd_db, db_size);
	if (!db || !darwin_cmd_db_valid(db)) {
		darwin_say("wifi_pcie: invalid RPMh command database\n");
		return false;
	}

	if (on) {
		/* Look up all VRMs and record initial state first. */
		for (unsigned i = 0; i < RAIL_COUNT; i++) {
			rails[i].was_on = spmi_ldo_enabled(rails[i].spmi_id) == 1;
			if (!darwin_vreg_find(&rails[i].vreg, db, db_size, rails[i].rpmh_name, CMD_DB_VRM)) {
				darwin_say("wifi_pcie: cmd_db lookup failed for %s\n", rails[i].rpmh_name);
				return false;
			}
		}
		if (!darwin_vreg_find(&cx_rail, db, db_size, "cx.lvl", CMD_DB_ARC) ||
		    !darwin_vreg_find(&xo_rail, db, db_size, "xo.lvl", CMD_DB_ARC)) {
			darwin_say("wifi_pcie: cmd_db lookup failed for cx.lvl/xo.lvl\n");
			return false;
		}
		/* Batch 1: PCIe0 DT supplies ldoc3 (1200), ldoa5 (880), cx.lvl at NOM (257), xo.lvl (CXO refclk) on. */
		darwin_vreg_on(&r1, &rails[0].vreg, rails[0].mv, PMIC5_LDO_MODE_HPM, NULL);
		darwin_vreg_on(&r1, &rails[1].vreg, rails[1].mv, PMIC5_LDO_MODE_HPM, NULL);
		darwin_vreg_level(&r1, &cx_rail, RPMH_REGULATOR_LEVEL_NOM);
		darwin_vreg_add(&r1, &xo_rail, ARC_LEVEL, 3, true);   /* clk-rpmh.c: XO level 3 turns CXO on */
		if (!send_req(&r1)) {
			return false;
		}
		rails_voted_on = true;
		/* Batch 2: QCA6390 chip supplies ldoa1, ldoa7, ldoc2, ldoc11 (4 * 3 = 12 <= 16). */
		for (unsigned i = 2; i < RAIL_COUNT; i++) {
			darwin_vreg_on(&r2, &rails[i].vreg, rails[i].mv, PMIC5_LDO_MODE_HPM, NULL);
		}
		if (!send_req(&r2)) {
			return false;
		}
		return true;
	}

	/* Off: withdraw only what we turned on (leave rails that were already on before us alone). */
	for (unsigned i = 0; i < RAIL_COUNT; i++) {
		if (rails[i].vreg.voted && !rails[i].was_on) {
			darwin_vreg_off(&r1, &rails[i].vreg);
		} else {
			rails[i].vreg.voted = false;
		}
	}
	if (cx_rail.voted) {
		darwin_vreg_off(&r1, &cx_rail);
	}
	if (xo_rail.voted) {
		darwin_vreg_add(&r1, &xo_rail, ARC_LEVEL, 0, false);
		xo_rail.voted = false;
	}
	if (r1.count > 0) {
		(void)send_req(&r1);
	}
	rails_voted_on = false;
	return true;
}

/* Vote-based PCIe0 branch clock through GCC VOTE register 0x5200c (Linux gcc-sm8150.c). */
static bool
pcie_vote_branch(unsigned bit, uint32_t cbcr, const char *name)
{
	if (!darwin_cc_vote_on(&gcc_journal, &gcc_cc, 0x5200c, bit, cbcr, name)) {
		darwin_say("wifi_pcie: vote branch %s failed (vote 0x5200c=%#x cbcr=%#x)\n",
		    name, rd(pcie_gcc + 0x5200c), rd(pcie_gcc + cbcr));
		return false;
	}
	return true;
}

static bool
gcc_clocks_on(void)
{
	/* GDSC pcie_0 (0x6b004). */
	if (!darwin_cc_gdsc_on(&gcc_journal, &gcc_cc, 0x6b004, "pcie_0_gdsc")) {
		darwin_say("wifi_pcie: GDSC pcie_0 failed (gdscr %#x)\n", rd(pcie_gcc + 0x6b004));
		return false;
	}
	/* RCGs: aux_clk_src = bi_tcxo (src 0) / 1 = 19.2 MHz at 0x6b02c;
	 * phy_refgen_clk_src = gpll0_main (src 1) / 6 = 100 MHz at 0x6f014 (DT max-clock-frequency = 100 MHz). */
	struct darwin_cc_rcg aux_rcg = { .halves = 2, .source = 0, .m = 0, .n = 0 };
	struct darwin_cc_rcg refgen_rcg = { .halves = 12, .source = 1, .m = 0, .n = 0 };

	if (!darwin_cc_rcg_set(&gcc_journal, &gcc_cc, 0x6b02c, &aux_rcg, 16, "pcie_0_aux_src") ||
	    !darwin_cc_rcg_set(&gcc_journal, &gcc_cc, 0x6f014, &refgen_rcg, 16, "pcie_phy_refgen_src")) {
		darwin_say("wifi_pcie: RCG setup failed (aux cmd=%#x cfg=%#x, refgen cmd=%#x cfg=%#x)\n",
		    rd(pcie_gcc + 0x6b02c), rd(pcie_gcc + 0x6b030), rd(pcie_gcc + 0x6f014), rd(pcie_gcc + 0x6f018));
		return false;
	}
	/* Non-voted CBCRs first: clkref (0x8c00c), refgen branch (0x6f02c), phy_aux (0x6f004). */
	static const struct { uint32_t off; const char *name; } plain[] = {
		{ 0x8c00c, "pcie_0_clkref" },
		{ 0x6f02c, "pcie0_phy_refgen" },
		{ 0x6f004, "pcie_phy_aux" },
	};
	for (unsigned i = 0; i < sizeof(plain) / sizeof(plain[0]); i++) {
		if (!darwin_cc_branch_on(&gcc_journal, &gcc_cc, plain[i].off, plain[i].name)) {
			darwin_say("wifi_pcie: plain branch %s failed\n", plain[i].name);
			return false;
		}
	}
	/* Voted branches in 0x5200c: bit0 slv_axi, bit1 mstr_axi, bit2 cfg_ahb, bit3 aux, bit5 slv_q2a. */
	if (!pcie_vote_branch(0, 0x6b014, "pcie_0_slv_axi") ||
	    !pcie_vote_branch(1, 0x6b018, "pcie_0_mstr_axi") ||
	    !pcie_vote_branch(2, 0x6b01c, "pcie_0_cfg_ahb") ||
	    !pcie_vote_branch(3, 0x6b020, "pcie_0_aux") ||
	    !pcie_vote_branch(5, 0x6b010, "pcie_0_slv_q2a")) {
		return false;
	}
	/* Reset core + phy BCR (pci-msm.c asserts/deasserts resets after enabling clocks). */
	wr(pcie_gcc + 0x6b000, 1);
	wr(pcie_gcc + 0x6c01c, 1);
	sleep_ms(1);
	wr(pcie_gcc + 0x6b000, 0);
	wr(pcie_gcc + 0x6c01c, 0);
	sleep_ms(10);
	darwin_say("wifi_pcie: GCC GDSCR=%#x VOTE=%#x CBCRs cfg=%#x aux=%#x mstr=%#x slv=%#x pipe=%#x clkref=%#x refgen=%#x\n",
	    rd(pcie_gcc + 0x6b004), rd(pcie_gcc + 0x5200c), rd(pcie_gcc + 0x6b01c), rd(pcie_gcc + 0x6b020),
	    rd(pcie_gcc + 0x6b018), rd(pcie_gcc + 0x6b014), rd(pcie_gcc + 0x6b024),
	    rd(pcie_gcc + 0x8c00c), rd(pcie_gcc + 0x6f02c));
	return true;
}

static void
pcie_shutdown(void)
{
	if (pcie_parfi) {
		wr(pcie_parfi + PARF_LTSSM, rd(pcie_parfi + PARF_LTSSM) & ~(1u << 8));
	}
	if (pcie_phyi) {
		wr(pcie_phyi + 0x840, 3);
	}
	if (pcie_tlmm) {
		gpio_output(35, false, PULL_DOWN, 2);
		sleep_ms(2);
	}
	darwin_cc_undo(&gcc_journal);
	restore_gpios();
	if (rails_voted_on) {
		(void)rails_vote(false);
		rails_voted_on = false;
	}
	darwin_say("wifi_pcie: cleanup complete (cx.lvl voted=%d, ldoc3 en now %d, ldoa7 en now %d)\n",
	    cx_rail.voted, spmi_ldo_enabled(0x542), spmi_ldo_enabled(0x146));
}


static uint32_t
ep_cfg_read32(uint32_t bus, uint32_t devfn, uint32_t reg)
{
	/* Map iATU region 0 for this BDF onto host ECAM window 0x60100000 (4 KiB). */
	uint32_t type = (bus == 1) ? IATU_TYPE_CFG0 : 0x05u;
	uint32_t bdf_target = (bus << 24) | (devfn << 16);
	uint32_t host_lo = 0x60100000u;

	wr(pcie_iatu + IATU_CTRL2, 0);
	__asm__ volatile("dsb sy" ::: "memory");
	wr(pcie_iatu + IATU_CTRL1, type);
	wr(pcie_iatu + IATU_LBAR, host_lo);
	wr(pcie_iatu + IATU_UBAR, 0);
	wr(pcie_iatu + IATU_LAR, host_lo + 0xfff);
	wr(pcie_iatu + IATU_LTAR, bdf_target);
	wr(pcie_iatu + IATU_UTAR, 0);
	__asm__ volatile("dsb sy" ::: "memory");
	wr(pcie_iatu + IATU_CTRL2, 1u << 31);
	__asm__ volatile("dsb sy" ::: "memory");
	return rd(pcie_conf + (reg & 0xffcu));
}

static void
pcie_survey(void)
{
	darwin_say("wifi_pcie=1: read-only survey of M1971 PCIe0 / QCA6390 (writes nothing)\n");
	pcie_tlmm = ml_io_map(darwin_board()->pins.tlmm, TLMM_SIZE);
	pcie_gcc = ml_io_map(darwin_board()->clocks.gcc, GCC_SIZE);
	if (pcie_tlmm == 0 || pcie_gcc == 0) {
		darwin_say("wifi_pcie: TLMM or GCC mapping failed\n");
		return;
	}
	print_pins();
	for (unsigned i = 0; i < RAIL_COUNT; i++) {
		darwin_say("wifi_pcie: survey rail %s SPMI id %#x enable=%d\n",
		    rails[i].rpmh_name, rails[i].spmi_id, spmi_ldo_enabled(rails[i].spmi_id));
	}
	darwin_say("wifi_pcie: GCC GDSCR pcie0 %#x, CBCRs aux=%#x mstr=%#x slv=%#x cfg=%#x pipe=%#x clkref=%#x phy_aux=%#x refgen=%#x BCR=%#x PHY_BCR=%#x\n",
	    rd(pcie_gcc + 0x6b004), rd(pcie_gcc + 0x6b020), rd(pcie_gcc + 0x6b018),
	    rd(pcie_gcc + 0x6b014), rd(pcie_gcc + 0x6b01c), rd(pcie_gcc + 0x6b024),
	    rd(pcie_gcc + 0x8c00c), rd(pcie_gcc + 0x6f004), rd(pcie_gcc + 0x6f02c),
	    rd(pcie_gcc + 0x6b000), rd(pcie_gcc + 0x6c01c));
	darwin_say("wifi_pcie=1 survey finished.\n");
}

static void
pcie_link_probe(void)
{
	darwin_say("wifi_pcie=2: powering QCA6390 PCIe0 link (HAKIOS vreg + vendor pci-msm sequence)\n");
	pcie_tlmm = ml_io_map(darwin_board()->pins.tlmm, TLMM_SIZE);
	pcie_gcc = ml_io_map(darwin_board()->clocks.gcc, GCC_SIZE);
	pcie_parfi = ml_io_map(0x1c00000u, PARF_SIZE);
	pcie_phyi = ml_io_map(0x1c06000u, PHY_SIZE);
	pcie_dbi = ml_io_map(0x60000000u, DBI_SIZE);
	pcie_elbi = ml_io_map(0x60000f20u, ELBI_SIZE);
	pcie_iatu = ml_io_map(0x60001000u, IATU_SIZE);
	pcie_conf = ml_io_map(0x60100000u, ECAM_SIZE);
	if (!pcie_tlmm || !pcie_gcc || !pcie_parfi || !pcie_phyi || !pcie_dbi || !pcie_elbi || !pcie_iatu || !pcie_conf) {
		darwin_say("wifi_pcie: MMIO mapping failed\n");
		goto fail;
	}
	print_pins();
	save_gpio(35);
	save_gpio(36);
	save_gpio(37);
	save_gpio(169);

	gpio_output(35, false, PULL_DOWN, 2);
	sleep_ms(2);

	if (!rails_vote(true)) {
		darwin_say("wifi_pcie: powering rails failed\n");
		goto fail;
	}
	sleep_ms(20);
	unsigned en_count = 0;

	for (unsigned i = 0; i < RAIL_COUNT; i++) {
		int en = spmi_ldo_enabled(rails[i].spmi_id);

		if (en == 1) en_count++;
		darwin_say("wifi_pcie: rail %-7s SPMI %#x enable=%d target_mv=%u\n",
		    rails[i].rpmh_name, rails[i].spmi_id, en, rails[i].mv);
	}
	darwin_say("wifi_pcie: SPMI rails enabled %u of %u (cx.lvl voted=%d)\n", en_count, (unsigned)RAIL_COUNT, cx_rail.voted);

	gpio_configure(36, 1, PULL_UP, 2, false);
	gpio_output(37, true, PULL_UP, 2);   /* refclk / wake */
	gpio_output(169, false, PULL_UP, 16);

	gcc_cc.base = pcie_gcc;
	if (!gcc_clocks_on()) {
		darwin_say("wifi_pcie: GCC clocks failed\n");
		goto fail;
	}

	wr(pcie_parfi + PARF_DEVICE_TYPE, 0x4);
	wr(pcie_parfi + PARF_PM_CTRL, rd(pcie_parfi + PARF_PM_CTRL) & ~(1u << 5));
	wr(pcie_parfi + PARF_PHY_CTRL, rd(pcie_parfi + PARF_PHY_CTRL) & ~1u);
	wr(pcie_parfi + PARF_DBI_BASE_ADDR, 0);
	wr(pcie_parfi + PARF_SYS_CTRL, 0x365E);
	wr(pcie_parfi + PARF_MHI_CLOCK_RESET_CTRL, rd(pcie_parfi + PARF_MHI_CLOCK_RESET_CTRL) | 0x10u);
	wr(pcie_parfi + PARF_SLV_ADDR_SPACE_SIZE, 0x04000000u);
	wr(pcie_parfi + PARF_AXI_MSTR_WR_ADDR_HALT, rd(pcie_parfi + PARF_AXI_MSTR_WR_ADDR_HALT) | (1u << 31));

	wr(pcie_phyi + 0x840, rd(pcie_phyi + 0x840) & ~(1u << 4));
	for (unsigned i = 0; i < sizeof(pcie0_phy_seq) / sizeof(pcie0_phy_seq[0]); i++) {
		wr(pcie_phyi + pcie0_phy_seq[i].offset, pcie0_phy_seq[i].value);
	}
	sleep_ms(1);
	if (!pcie_vote_branch(4, 0x6b024, "pcie_0_pipe")) {
		darwin_say("wifi_pcie: pipe clock failed to enable\n");
		goto fail;
	}

	uint32_t phy_st = 0;
	unsigned phy_ms = 0;

	for (; phy_ms < 200; phy_ms++) {
		phy_st = rd(pcie_phyi + 0x814);
		if ((phy_st & 1u) == 0 && (phy_st & (1u << 6)) == 0) {
			break;
		}
		sleep_ms(1);
	}
	darwin_say("wifi_pcie: PHY status(0x814)=%#x after %u ms (pipe CBCR %#x)\n", phy_st, phy_ms, rd(pcie_gcc + 0x6b024));

	gpio_output(169, true, PULL_UP, 16);
	sleep_ms(2);
	gpio_output(35, true, PULL_UP, 2);
	sleep_ms(100);

	wr(pcie_dbi + 0x04, 0x00000007u);
	wr(pcie_dbi + 0x18, 0x00010100u);    /* primary=0, secondary=1, subordinate=1 */

	wr(pcie_dbi + DBI_AUX_CLK_FREQ, 0x14);
	wr(pcie_dbi + DBI_ACK_F_ASPM_CTRL, rd(pcie_dbi + DBI_ACK_F_ASPM_CTRL) | (1u << 15));

	wr(pcie_dbi + DBI_GEN3_GEN2_CTRL, (rd(pcie_dbi + DBI_GEN3_GEN2_CTRL) & ~0x1f00u) | 0x0100u);
	wr(pcie_dbi + DBI_GEN3_EQ_CONTROL, rd(pcie_dbi + DBI_GEN3_EQ_CONTROL) | 0x20u);
	wr(pcie_dbi + DBI_GEN3_RELATED, rd(pcie_dbi + DBI_GEN3_RELATED) & ~1u);
	wr(pcie_dbi + DBI_GEN3_MISC_CONTROL, rd(pcie_dbi + DBI_GEN3_MISC_CONTROL) | 1u);
	wr(pcie_dbi + DBI_GEN3_SPCIE_CAP, 0x55555555u);
	wr(pcie_dbi + DBI_GEN3_MISC_CONTROL, rd(pcie_dbi + DBI_GEN3_MISC_CONTROL) & ~1u);
	wr(pcie_parfi + PARF_LTSSM, rd(pcie_parfi + PARF_LTSSM) | (1u << 8));

	unsigned link_ms = 0;
	bool linked = false;
	uint32_t elbi_st = 0, lnkctl = 0;

	uint32_t last_ltssm = 0xffffffffu;
	unsigned last_change_ms = 0;

	for (; link_ms < 2000; link_ms++) {
		elbi_st = rd(pcie_elbi + ELBI_SYS_STTS);
		lnkctl = rd(pcie_dbi + DBI_LNKCTLSTS);
		uint32_t ltssm = (elbi_st >> 12) & 0x3f;

		if (ltssm != last_ltssm && (link_ms - last_change_ms) >= 0) {
			if (last_change_ms == 0 || link_ms - last_change_ms >= 20) {
				darwin_say("wifi_pcie: t=%ums LTSSM=0x%x elbi=%#x lnkctl=%#x phy=%#x parf0=%#x\n",
				    link_ms, ltssm, elbi_st, lnkctl, rd(pcie_phyi + 0x814), rd(pcie_parfi));
				last_change_ms = link_ms;
			}
			last_ltssm = ltssm;
		}
		if ((elbi_st & ELBI_SYS_STTS_LINK_UP) && (lnkctl & (1u << 29))) {
			linked = true;
			break;
		}
		sleep_ms(1);
	}
	darwin_say("wifi_pcie: link training %s after %u ms (ELBI_SYS_STTS=%#x, LNKCTLSTS=%#x, PARF_LTSSM=%#x, phy=%#x)\n",
	    linked ? "UP" : "NOT UP", link_ms, elbi_st, lnkctl, rd(pcie_parfi + PARF_LTSSM), phy_st);
	darwin_say("wifi_pcie: RC DBI [0]=%#x [4]=%#x [8]=%#x LNKCAP=%#x LNKCTLSTS=%#x\n",
	    rd(pcie_dbi + 0x00), rd(pcie_dbi + 0x04), rd(pcie_dbi + 0x08), rd(pcie_dbi + DBI_LNKCAP), rd(pcie_dbi + DBI_LNKCTLSTS));

	for (unsigned bus = 1; bus <= 3; bus++) {
		for (unsigned dev = 0; dev < (bus == 1 ? 1u : 8u); dev++) {
			uint32_t id = ep_cfg_read32(bus, dev << 3, 0);

			if (id != 0xffffffffu && id != 0) {
				uint32_t cls_rev = ep_cfg_read32(bus, dev << 3, 8);
				uint32_t bar0 = ep_cfg_read32(bus, dev << 3, 0x10);

				darwin_say("wifi_pcie: FOUND PCI %u:%02x.0 id=%#x class/rev=%#x bar0=%#x\n",
				    bus, dev, id, cls_rev, bar0);
			}
		}
	}

	pcie_shutdown();
	darwin_say("wifi_pcie=2 finished: PCIe link probe complete and everything restored.\n");
	return;

fail:
	pcie_shutdown();
	darwin_say("wifi_pcie=2 failed; cleanup completed.\n");
}


void
darwin_wifi_pcie_init(void)
{
	int32_t asked = 0;

	if (!PE_parse_boot_argn("wifi_pcie", &asked, sizeof(asked)) || asked == 0) {
		return;
	}
	if (!darwin_board_has(DARWIN_HAS_SPEAKER_CS35L41)) {
		int32_t board_override = 0;

		if (!PE_parse_boot_argn("wifi_pcie_board", &board_override, sizeof(board_override)) || board_override == 0) {
			darwin_say("wifi_pcie: this board is not M1971; refusing to touch PCIe0\n");
			return;
		}
	}
	if (darwin_board()->pins.tlmm == 0 || darwin_board()->clocks.gcc == 0) {
		darwin_say("wifi_pcie: board data has no tlmm or gcc\n");
		return;
	}
	if (asked == 1) {
		pcie_survey();
	} else if (asked == 2) {
		pcie_link_probe();
	} else {
		darwin_say("wifi_pcie: unsupported value %d (use 1 read-only survey or 2 link enumeration)\n", asked);
	}
}




