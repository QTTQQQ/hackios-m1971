/*
 * Cirrus Logic CS48L32 audio codec on the Meizu 16s (M1971).
 *
 * The wiring comes from the M1971 live FDT:
 *   - serial engine at 0x88c000 (QUP0 SE3, logical QUP3);
 *   - data/clock/chip-select pins gpio144..147 as qup3;
 *   - reset on gpio143 and interrupt on gpio123, all in the SOUTH TLMM tile;
 *   - VDD_A, VDD_IO1 and VDD1_CP are PM8150 S4 at 1.8 V; VDD_D is always on at 1.2 V.
 *
 * The register transport is the Tacna/CS48L32 SPI format used by the vendor driver: a 32-bit
 * big-endian register address, 32 padding bits and a 32-bit big-endian value. The module's
 * cs48l32_spi_regmap sets reg_bits=32, pad_bits=32 and val_bits=32. A read sets bit 31 in the
 * register word. DEVID is register 0, REVID is register 4 and the OTP revision is register 0x10.
 * The vendor device-init sequence uses boot status 0xa8 bit 0 for the CS48 family and checks
 * error status 0x18014 bit 3 before accepting a device ID of 0x48a32 or 0x48a33.
 *
 * cs48l32=-1  looks only: reads the GCC and pin registers without mapping the serial engine,
 *             switching a clock, resetting the codec or sending a byte.
 * cs48l32=1   enables the PM8150 S4 rail and MCLK vote, holds the codec in reset while power
 *             rises, releases reset, selects SPI mode 0 through register 0x90, polls boot and
 *             error status, then reads DEVID, REVID and OTP revision. If GENI does not answer,
 *             it retries through GPIO SPI mode 0.
 * cs48l32_transfer_look=1 logs GENI read results and transfer state, value 2 also tries the device ID
 * after a boot error, and value 3 applies the ROM clk32k-src setting after identification.
 *
 * The probe selects SPI mode 0, follows the ROM boot/error check including MCU_CTRL1 and the
 * boot-status acknowledgement, and identifies the codec before configuring its audio paths.
 */
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/board/audio.h>
#include <sys/board/input.h>
#include <sys/systm.h>

#include "kernel.h"
#include "board.h"
#include "log.h"
#define DARWIN_MMIO_SYNC
#include "mmio.h"
#include "time.h"
#include "cmd_db.h"
#include "qcom_cc.h"
#include "qcom_vreg.h"
#include "rpmh.h"

static vm_offset_t tlmm, audio_tlmm, gcc, se;
#define DARWIN_TLMM tlmm
#include "tlmm.h"

#define WIRED (&darwin_board()->codec_cs48l32)

#define GCC_PHYS                (darwin_board()->clocks.gcc)
#define GCC_SIZE                0x100000UL
#define GCC_VOTE                (gcc + WIRED->vote_register)
#define GCC_M_AHB               (gcc + WIRED->clocks[0])
#define GCC_S_AHB               (gcc + WIRED->clocks[1])
#define GCC_SE_CBCR             (gcc + WIRED->clocks[2])
#define GCC_SE_CMD              (WIRED->clocks[2] + 0x04)
#define GCC_SE_CFG              (WIRED->clocks[2] + 0x08)
#define GCC_SE_DFSR             (WIRED->clocks[2] + 0x18)
#define GCC_SE_PERF_CFG(level)  (WIRED->clocks[2] + 0x20 + 4 * (level))
#define GCC_SE_PERF_M(level)    (WIRED->clocks[2] + 0x60 + 4 * (level))
#define GCC_SE_PERF_N(level)    (WIRED->clocks[2] + 0xa0 + 4 * (level))

#define VOTE_M_AHB              (1u << WIRED->votes[0])
#define VOTE_S_AHB              (1u << WIRED->votes[1])
#define VOTE_SE                 (1u << WIRED->votes[2])

#define XO_HZ                   19200000u
#define SPI_HZ                  400000u
#define DSP_SPI_HZ              9600000u
#define SE_SIZE                 0x4000UL

#define CS48L32_DEVID           0x00000000u
#define CS48L32_REVID           0x00000004u
#define CS48L32_OTP_REV         0x00000010u
#define CS48L32_CONTROL_IF      0x00000090u
#define CS48L32_CLK32K_1        0x00001400u
#define CS48L32_CLK32K_1_MASK   0x00000043u
#define CS48L32_CLK32K_1_VALUE  0x00000042u
#define CS48L32_BOOT_STATUS     0x000000a8u
#define CS48L32_BOOT_READY      (1u << 0)
#define CS48L32_MCU_CTRL1       0x00000804u
#define CS48L32_MCU_BOOT_FAILED (1u << 8)
#define CS48L32_ERROR_STATUS    0x00018014u
#define CS48L32_BOOT_ERROR      (1u << 3)
#define CS48L32_ID              0x00048a32u
#define CS48L33_ID              0x00048a33u
#define CS48L32_READ            0x80000000u
#define CS48L32_VA_MV           1800u
#define CS48L32_DSP1_BASE       0x02b80000u
#define CS48L32_DSP1_SYSINFO    0x025e0000u
#define CS48L32_DSP1_XM         0x02800000u
#define CS48L32_DSP1_XM_PACKED  0x02000000u
#define CS48L32_DSP1_YM_PACKED  0x02c00000u
#define CS48L32_DSP1_PM_PACKED  0x03800000u
#define CS48L32_DSPSRAM_BASE    0x00017000u
#define CS48L32_DSP1_CORE_CTL   (CS48L32_DSP1_BASE + 0x41000u)
#define CS48L32_DSP1_SOFT_RESET (CS48L32_DSP1_BASE + 0x00010u)
#define CS48L32_DSP1_STATUS     (CS48L32_DSP1_BASE + 0x00004u)
#define CS48L32_DSP1_SCRATCH(n) (CS48L32_DSP1_BASE + 0x005c0u + 8u * (n))
#define CS48L32_CLOCK32K        0x00001400u
#define CS48L32_SYSTEM_CLOCK1   0x00001404u
#define CS48L32_SYSTEM_CLOCK2   0x00001408u
#define CS48L32_SAMPLE_RATE1    0x00001420u
#define CS48L32_FLL1_CONTROL1   0x00001c00u
#define CS48L32_FLL1_CONTROL2   0x00001c04u
#define CS48L32_FLL1_CONTROL3   0x00001c08u
#define CS48L32_FLL1_CONTROL4   0x00001c0cu
#define CS48L32_FLL1_CONTROL6   0x00001c14u
#define CS48L32_IRQ1_STS_6      0x000180a4u
#define CS48L32_FLL1_LOCK       (1u << 0)
#define CS48L32_CHARGE_PUMP1    0x00002000u
#define CS48L32_MICBIAS_CTRL1   0x00002410u
#define CS48L32_MICBIAS_CTRL5   0x00002418u
#define CS48L32_INPUT_CONTROL   0x00004000u
#define CS48L32_INPUT1_CONTROL1 0x00004020u
#define CS48L32_IN1L_CONTROL1   0x00004024u
#define CS48L32_IN1L_CONTROL2   0x00004028u
#define CS48L32_ADC1L_CONTROL1  0x00004688u
#define CS48L32_ASP1_ENABLES1   0x00006000u
#define CS48L32_ASP1_CONTROL1   0x00006004u
#define CS48L32_ASP1_CONTROL2   0x00006008u
#define CS48L32_ASP1_CONTROL3   0x0000600cu
#define CS48L32_ASP1_DATA1      0x00006030u
#define CS48L32_ASP1_DATA5      0x00006040u
#define CS48L32_ASP1TX1_INPUT1  0x00008200u
#define CS48L32_ASP1TX2_INPUT1  0x00008210u
#define CS48L32_GPIO3_CTRL1     0x00000c10u
#define CS48L32_GPIO6_CTRL1     0x00000c1cu
#define CS48L32_GPIO_FN_MASK    0x000007ffu
#define CS48L32_GPIO_FN_ASP1    0u
#define CS48L32_INPUT_CONTROL3  0x00004014u
#define RSC_SIZE                0x10000UL

static struct darwin_cc gcc_cc = { .name = "gcc" };
static struct darwin_cc_journal gcc_journal;
static uint32_t se_source_hz, se_clock_select;
static struct darwin_vreg va_supply;
static vm_offset_t va_rsc;
static bool mclk_voted;
static bool mic_dsp_running, mic_dsp_memory_on, mic_path_active;

#define GENI_SPI_NAME "cs48l32"
#include "geni_spi.h"

struct saved_pin {
	vm_offset_t base;
	unsigned pin;
	uint32_t cfg, io;
};

static struct saved_pin saved[10];
static unsigned saved_count;
static bool clocks_started;
static bool bitbang_mode;
static bool bitbang_swap_data;
static bool reset_active_high;
static bool boot_configured;
static bool geni_cs_inverted;
static bool geni_manual_cs;
static bool transfer_status_look;
static bool geni_id_look;
static bool geni_clk32k_look;

static bool
cs48l32_va_on(void)
{
	const struct cmd_db_header *db;
	struct darwin_vreg_request request = { 0 };
	const char *problem;

	if (darwin_board()->rpmh.cmd_db == 0 || darwin_board()->rpmh.cmd_db_size == 0) {
		darwin_say("cs48l32: VA: no RPMh command database is described\n");
		return false;
	}
	db = (const struct cmd_db_header *)ml_io_map_wcomb(darwin_board()->rpmh.cmd_db,
	    darwin_board()->rpmh.cmd_db_size);
	if (db == NULL || !darwin_cmd_db_valid(db)) {
		darwin_say("cs48l32: VA: the RPMh command database is unavailable\n");
		return false;
	}
	if (!darwin_vreg_find(&va_supply, db, darwin_board()->rpmh.cmd_db_size, "smpa4", CMD_DB_VRM)) {
		return false;
	}
	va_rsc = ml_io_map(darwin_board()->rpmh.rsc, RSC_SIZE);
	if (va_rsc == 0) {
		darwin_say("cs48l32: VA: the RPMh command sequencer could not be mapped\n");
		return false;
	}
	if (!darwin_vreg_on(&request, &va_supply, CS48L32_VA_MV, PMIC5_SMPS_MODE_AUTO, NULL)) {
		return false;
	}
	darwin_rpmh_lock();
	problem = darwin_vreg_send(va_rsc, darwin_board()->rpmh.tcs_offset, &request);
	darwin_rpmh_unlock();
	if (problem != NULL) {
		darwin_say("cs48l32: VA: smpa4 request: %s\n", problem);
	}
	if (!va_supply.voted) {
		return false;
	}
	sleep_ms(10);
	darwin_say("cs48l32: VA smpa4 enabled at %u mV in AUTO mode\n", CS48L32_VA_MV);
	return true;
}

static void
cs48l32_va_off(void)
{
	struct darwin_vreg_request request = { 0 };
	const char *problem;

	if (!va_supply.voted || va_rsc == 0) {
		return;
	}
	if (!darwin_vreg_off(&request, &va_supply)) {
		return;
	}
	darwin_rpmh_lock();
	problem = darwin_vreg_send(va_rsc, darwin_board()->rpmh.tcs_offset, &request);
	darwin_rpmh_unlock();
	if (problem != NULL) {
		darwin_say("cs48l32: VA smpa4 disable: %s\n", problem);
	} else {
		darwin_say("cs48l32: VA smpa4 vote withdrawn\n");
	}
}

static bool
cs48l32_mclk_vote(bool on)
{
	const struct cmd_db_header *db;
	uint32_t address, data = on ? 1u : 0u;
	const char *problem;

	db = (const struct cmd_db_header *)ml_io_map_wcomb(darwin_board()->rpmh.cmd_db,
	    darwin_board()->rpmh.cmd_db_size);
	address = darwin_cmd_db_address(db, darwin_board()->rpmh.cmd_db_size, "lnbclka2");
	if (address == 0) {
		darwin_say("cs48l32: MCLK: RPMh has no lnbclka2 resource\n");
		return false;
	}
	address += 4;                   /* clk-rpmh.c: a VRM clock's enable word is at +4 */
	if (va_rsc == 0) {
		va_rsc = ml_io_map(darwin_board()->rpmh.rsc, RSC_SIZE);
	}
	if (va_rsc == 0) {
		darwin_say("cs48l32: MCLK: the RPMh command sequencer could not be mapped\n");
		return false;
	}
	problem = darwin_rpmh_send_shared(va_rsc, darwin_board()->rpmh.tcs_offset, &address, &data, 1, false);
	if (problem != NULL) {
		darwin_say("cs48l32: MCLK: lnbclka2 vote %u: %s\n", data, problem);
		return false;
	}
	mclk_voted = on;
	darwin_say("cs48l32: MCLK: RPMh lnbclka2 (%#x) vote %s\n", address, on ? "enabled at 1" : "withdrawn");
	return true;
}

static void
save_pin_at(vm_offset_t base, unsigned pin)
{
	if (saved_count >= sizeof(saved) / sizeof(saved[0])) {
		return;
	}
	saved[saved_count].base = base;
	saved[saved_count].pin = pin;
	saved[saved_count].cfg = rd(base + 0x1000UL * pin);
	saved[saved_count].io = rd(base + 0x1000UL * pin + 4);
	saved_count++;
}

static void
save_pin(unsigned pin)
{
	save_pin_at(tlmm, pin);
}

static void
restore_pins(void)
{
	while (saved_count != 0) {
		struct saved_pin *pin = &saved[--saved_count];

		wr(pin->base + 0x1000UL * pin->pin + 4, pin->io & 2);
		wr(pin->base + 0x1000UL * pin->pin, pin->cfg);
	}
}

static bool
codec_clocks_on(void)
{
	uint32_t votes = VOTE_M_AHB | VOTE_S_AHB | VOTE_SE;
	uint32_t best = UINT32_MAX;

	gcc_cc.base = gcc;
	if (!darwin_cc_votes_on(&gcc_journal, &gcc_cc, WIRED->vote_register, votes, "cs48l32 qup0")) {
		return false;
	}
	if (rd(gcc + GCC_SE_DFSR) & 1) {
		for (uint32_t level = 0; level < 8; level++) {
			uint32_t hz = rcg_rate(rd(gcc + GCC_SE_PERF_CFG(level)), rd(gcc + GCC_SE_PERF_M(level)),
			    rd(gcc + GCC_SE_PERF_N(level)));

			if (hz >= SPI_HZ && hz < best) {
				best = hz;
				se_source_hz = hz;
				se_clock_select = level;
			}
		}
	} else {
		static const struct darwin_cc_rcg xo = { .source = 0, .halves = 2 };

		if (!darwin_cc_rcg_set(&gcc_journal, &gcc_cc, GCC_SE_CMD, &xo, 8, "cs48l32 se")) {
			return false;
		}
		se_source_hz = XO_HZ;
		se_clock_select = 0;
	}
	if (se_source_hz == 0 || !darwin_cc_cbcr_ready(rd(GCC_M_AHB)) ||
	    !darwin_cc_cbcr_ready(rd(GCC_S_AHB)) || (rd(GCC_SE_CBCR) & CC_CBCR_OFF)) {
		darwin_say("cs48l32: QUP0 SE3 clocks did not come on (votes %#x, clocks %#x %#x %#x, rate %#x)\n",
		    rd(GCC_VOTE), rd(GCC_M_AHB), rd(GCC_S_AHB), rd(GCC_SE_CBCR),
		    rd(gcc + GCC_SE_CFG));
		return false;
	}
	darwin_say("cs48l32: QUP0 SE3 clocks are on: votes %#x, M/S/SE %#x %#x %#x, source %u Hz\n",
	    rd(GCC_VOTE), rd(GCC_M_AHB), rd(GCC_S_AHB), rd(GCC_SE_CBCR), se_source_hz);
	clocks_started = true;
	return true;
}

static void
cs48l32_mclk_look(void)
{
	const struct cmd_db_header *db;
	const struct cmd_db_entry *entry;
	const uint8_t *data;
	unsigned slave = 0, length = 0;

	if (darwin_board()->rpmh.cmd_db == 0 || darwin_board()->rpmh.cmd_db_size == 0) {
		darwin_say("cs48l32: MCLK look: no RPMh command database is described\n");
		return;
	}
	db = (const struct cmd_db_header *)ml_io_map_wcomb(darwin_board()->rpmh.cmd_db,
	    darwin_board()->rpmh.cmd_db_size);
	entry = darwin_cmd_db_find(db, darwin_board()->rpmh.cmd_db_size, "lnbclka2", CMD_DB_ANY, &slave);
	if (entry == NULL) {
		darwin_say("cs48l32: MCLK look: RPMh has no lnbclka2 resource\n");
		return;
	}
	data = darwin_cmd_db_data(db, darwin_board()->rpmh.cmd_db_size, slave, entry, &length);
	darwin_say("cs48l32: MCLK look: lnbclka2 addr %#x kind %u data length %u",
	    entry->address, db->slave[slave].id, length);
	for (unsigned i = 0; data != NULL && i < length && i < 16; i++) {
		darwin_say(" %02x", data[i]);
	}
	darwin_say("\n");
}

static void
cs48l32_look(void)
{
	darwin_say("cs48l32: as found (cs48l32=-1: looking only): votes %#x, M/S/SE clocks %#x %#x %#x, "
	    "rate cfg %#x dfs %#x\n", rd(GCC_VOTE), rd(GCC_M_AHB), rd(GCC_S_AHB),
	    rd(GCC_SE_CBCR), rd(gcc + GCC_SE_CFG), rd(gcc + GCC_SE_DFSR));
	darwin_say("cs48l32: pins %u/%u/%u/%u cfg %#x %#x %#x %#x; reset gpio%u cfg %#x/%u; "
	    "irq gpio%u cfg %#x/%u\n",
	    WIRED->pins[0], WIRED->pins[1], WIRED->pins[2], WIRED->pins[3],
	    rd(GPIO_CFG(WIRED->pins[0])), rd(GPIO_CFG(WIRED->pins[1])), rd(GPIO_CFG(WIRED->pins[2])),
	    rd(GPIO_CFG(WIRED->pins[3])), WIRED->reset, rd(GPIO_CFG(WIRED->reset)),
	    rd(GPIO_IO(WIRED->reset)) & 1, WIRED->interrupt, rd(GPIO_CFG(WIRED->interrupt)),
	    rd(GPIO_IO(WIRED->interrupt)) & 1);
	darwin_say("cs48l32: cs48l32=-1: no clock, pin, reset or codec register was written\n");
	cs48l32_mclk_look();
}

static void
cs48l32_pins_save(void)
{
	for (unsigned i = 0; i < 4; i++) {
		save_pin(WIRED->pins[i]);
	}
	save_pin(WIRED->reset);
}

static void
cs48l32_hold_reset(void)
{
	/* The vendor device-init sequence requests reset low before its supplies rise. */
	gpio_output(WIRED->reset, reset_active_high, PULL_NONE, 2);
	sleep_ms(2);
}

static void
cs48l32_release_reset(void)
{
	/* The live pinctrl active state drives this line high while the codec is in use. */
	gpio_output(WIRED->reset, !reset_active_high, PULL_NONE, 2);
	sleep_ms(3);
}

static void
cs48l32_pins_on(void)
{
	unsigned muxed_pins = geni_manual_cs ? 3 : 4;

	for (unsigned i = 0; i < muxed_pins; i++) {
		gpio_configure(WIRED->pins[i], WIRED->pin_function, PULL_NONE, 6, false);
	}
	if (geni_manual_cs) {
		gpio_output(WIRED->pins[3], true, PULL_NONE, 2);
	}
	cs48l32_release_reset();
}

/*
 * The M1971 pinctrl group is ordered MISO, MOSI, SCLK, CS. This fallback uses mode 0 at
 * roughly 330 kHz.
 */
static void
cs48l32_bitbang_pins_on(void)
{
	gpio_output(WIRED->pins[3], true, PULL_NONE, 2);
	gpio_output(WIRED->pins[2], false, PULL_NONE, 2);
	if (bitbang_swap_data) {
		gpio_output(WIRED->pins[0], false, PULL_NONE, 2);
		gpio_configure(WIRED->pins[1], 0, PULL_NONE, 2, false);
	} else {
		gpio_output(WIRED->pins[1], false, PULL_NONE, 2);
		gpio_configure(WIRED->pins[0], 0, PULL_NONE, 2, false);
	}
}

static bool
cs48l32_bitbang_transfer(const uint8_t *tx, uint8_t *rx, uint32_t length)
{
	unsigned output = bitbang_swap_data ? WIRED->pins[0] : WIRED->pins[1];
	unsigned input = bitbang_swap_data ? WIRED->pins[1] : WIRED->pins[0];

	gpio_set(WIRED->pins[3], false);
	sleep_us(2);
	for (uint32_t i = 0; i < length; i++) {
		uint8_t incoming = 0;

		for (int bit = 7; bit >= 0; bit--) {
			gpio_set(output, (tx[i] >> bit) & 1);
			sleep_us(1);
			gpio_set(WIRED->pins[2], true);
			sleep_us(1);
			incoming = (uint8_t)((incoming << 1) | gpio_get(input));
			gpio_set(WIRED->pins[2], false);
			sleep_us(1);
		}
		rx[i] = incoming;
	}
	gpio_set(WIRED->pins[3], true);
	sleep_us(5);
	return true;
}

static bool
cs48l32_geni_transfer(const uint8_t *tx, uint8_t *rx, uint32_t length)
{
	bool ok;

	if (geni_manual_cs) {
		gpio_set(WIRED->pins[3], false);
		sleep_us(2);
	}
	ok = geni_transfer(tx, rx, length);
	if (geni_manual_cs) {
		gpio_set(WIRED->pins[3], true);
		sleep_us(2);
	}
	return ok;
}

static bool
cs48l32_set_spi_hz(uint32_t hz)
{
	uint32_t divider;

	if (bitbang_mode) {
		return false;
	}
	if (rd(GENI_STATUS) & 1) {
		darwin_say("cs48l32: cannot change SPI rate while a GENI command is running\n");
		return false;
	}
	divider = (se_source_hz + hz - 1) / hz;
	if (divider == 0) {
		divider = 1;
	}
	wr(GENI_SER_M_CLK_CFG, divider << 4 | 1);
	darwin_say("cs48l32: SPI rate requested %u Hz, divider %u, actual %u Hz\n",
	    hz, divider, se_source_hz / divider);
	return true;
}

static bool
cs48l32_read(uint32_t reg, uint32_t *value)
{
	static unsigned logged;
	static unsigned status_logged;
	uint8_t tx[12] = { 0 }, rx[12] = { 0 };
	uint32_t address = reg | CS48L32_READ;
	bool transferred;

	tx[0] = (uint8_t)(address >> 24);
	tx[1] = (uint8_t)(address >> 16);
	tx[2] = (uint8_t)(address >> 8);
	tx[3] = (uint8_t)address;
	if (bitbang_mode) {
		(void)cs48l32_bitbang_transfer(tx, rx, sizeof(tx));
		transferred = true;
	} else {
		transferred = cs48l32_geni_transfer(tx, rx, sizeof(tx));
	}
	if (transfer_status_look && !bitbang_mode) {
		darwin_say("cs48l32: RX transaction reg %#x returned %s, command status %#x, RX status %#x, RX watermark %#x, transfer cfg %#x, demux %#x, pinmux %#x/%#x/%#x/%#x\n",
		    reg, transferred ? "complete" : "failed", rd(GENI_M_IRQ_STATUS), rd(GENI_RX_FIFO_STATUS),
		    rd(GENI_RX_WATERMARK), rd(SPI_TRANS_CFG), rd(SPI_DEMUX_SEL), rd(GPIO_CFG(WIRED->pins[0])),
		    rd(GPIO_CFG(WIRED->pins[1])), rd(GPIO_CFG(WIRED->pins[2])), rd(GPIO_CFG(WIRED->pins[3])));
	}
	if (!transferred) {
		return false;
	}
	if (logged < 4) {
		darwin_say("cs48l32: raw read register %#x: "
		    "%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
		    reg, rx[0], rx[1], rx[2], rx[3], rx[4], rx[5], rx[6], rx[7],
		    rx[8], rx[9], rx[10], rx[11]);
		logged++;
	}
	if (!bitbang_mode && status_logged < 4) {
		darwin_say("cs48l32: GENI status cfg=%#x demux=%#x inv=%#x cmd=%#x irq=%#x rx=%#x tx=%#x\n",
		    rd(SPI_TRANS_CFG), rd(SPI_DEMUX_SEL), rd(SPI_DEMUX_OUTPUT_INV), rd(GENI_M_CMD0),
		    rd(GENI_M_IRQ_STATUS), rd(GENI_RX_FIFO_STATUS), rd(GENI_TX_FIFO_STATUS));
		status_logged++;
	}
	*value = (uint32_t)rx[8] << 24 | (uint32_t)rx[9] << 16 | (uint32_t)rx[10] << 8 | rx[11];
	if (transfer_status_look && !bitbang_mode) {
		darwin_say("cs48l32: GENI read result register %#x = %#x\n", reg, *value);
	}
	return true;
}

static bool
cs48l32_write(uint32_t reg, uint32_t value)
{
	static unsigned logged;
	uint8_t tx[12] = { 0 }, rx[12] = { 0 };

	tx[0] = (uint8_t)(reg >> 24);
	tx[1] = (uint8_t)(reg >> 16);
	tx[2] = (uint8_t)(reg >> 8);
	tx[3] = (uint8_t)reg;
	tx[8] = (uint8_t)(value >> 24);
	tx[9] = (uint8_t)(value >> 16);
	tx[10] = (uint8_t)(value >> 8);
	tx[11] = (uint8_t)value;
	if (bitbang_mode) {
		(void)cs48l32_bitbang_transfer(tx, rx, sizeof(tx));
	} else if (!cs48l32_geni_transfer(tx, rx, sizeof(tx))) {
		return false;
	}
	if (logged < 4) {
		darwin_say("cs48l32: raw write register %#x = %#x: "
		    "%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
		    reg, value, tx[0], tx[1], tx[2], tx[3], tx[4], tx[5], tx[6], tx[7],
		    tx[8], tx[9], tx[10], tx[11]);
		logged++;
	}
	return true;
}

/*
 * The vendor Tacna probe waits 20 ms after releasing reset, then writes 0x90 = 0 to put the
 * control interface in SPI mode 0 before it polls for boot completion. Without this write the
 * codec can leave MISO undriven even though the GENI transaction itself succeeds.
 */
static bool
cs48l32_configure_boot(void)
{
	if (boot_configured) {
		return true;
	}
	sleep_ms(20);
	if (!cs48l32_write(CS48L32_CONTROL_IF, 0)) {
		darwin_say("cs48l32: the SPI mode 0 control-interface write failed\n");
		return false;
	}
	sleep_ms(1);
	boot_configured = true;
	darwin_say("cs48l32: control interface set to SPI mode 0 (register 0x%x)\n", CS48L32_CONTROL_IF);
	return true;
}

static bool
cs48l32_wait_for_boot(void)
{
	unsigned attempts = 50;
	uint32_t status = 0, error = 0;

	for (unsigned attempt = 0; attempt < attempts; attempt++) {
		if (cs48l32_read(CS48L32_BOOT_STATUS, &status) && (status & CS48L32_BOOT_READY)) {
			return true;
		}
		if (cs48l32_read(CS48L32_ERROR_STATUS, &error) && (error & CS48L32_BOOT_ERROR)) {
			uint32_t control = 0, readback = 0;

			if (!cs48l32_read(CS48L32_MCU_CTRL1, &control)) {
				darwin_say("cs48l32: could not read MCU_CTRL1 after boot error %#x\n", error);
				return false;
			}
			if (control & CS48L32_MCU_BOOT_FAILED) {
				darwin_say("cs48l32: MCU boot failed: error status %#x, MCU_CTRL1 %#x\n",
				    error, control);
				return false;
			}
			if (!cs48l32_write(CS48L32_BOOT_STATUS, status | CS48L32_BOOT_READY)) {
				darwin_say("cs48l32: could not acknowledge boot status %#x\n", status);
				return false;
			}
			(void)cs48l32_read(CS48L32_BOOT_STATUS, &readback);
			(void)cs48l32_read(CS48L32_ERROR_STATUS, &error);
			darwin_say("cs48l32: boot status %#x acknowledged after MCU_CTRL1 %#x: "
			    "status %#x, error %#x\n", status, control, readback, error);
			return true;
		}
		sleep_ms(1);
	}
	darwin_say("cs48l32: codec did not report boot ready (status %#x, error %#x)\n",
	    status, error);
	return false;
}

static bool
cs48l32_identify(uint32_t *id_out, uint32_t *revision_out, uint32_t *otp_out)
{
	if (!cs48l32_configure_boot()) {
		return false;
	}
	bool booted = cs48l32_wait_for_boot();

	if (!booted && !bitbang_mode && !geni_id_look) {
		return false;
	}
	if (!booted) {
		darwin_say("cs48l32: boot status did not report ready; still reading the device ID\n");
	}
	for (unsigned attempt = 0; attempt < 5; attempt++) {
		uint32_t id = 0, revision = 0, otp = 0;
		uint32_t device;

		if (cs48l32_read(CS48L32_DEVID, &id) && cs48l32_read(CS48L32_REVID, &revision) &&
		    cs48l32_read(CS48L32_OTP_REV, &otp)) {
			device = id & 0x00ffffffu;
			if (device == CS48L32_ID || device == CS48L33_ID) {
				*id_out = device;
				*revision_out = revision;
				*otp_out = otp;
				darwin_say("cs48l32: codec DEVID %#x (%s), REVID %#x, OTP revision %#x: match\n",
				    device, device == CS48L32_ID ? "CS48L32" : "CS48L33", revision, otp);
				return true;
			}
		}
		sleep_ms(10);
	}
	darwin_say("cs48l32: codec did not answer with a CS48L32 or CS48L33 device ID\n");
	return false;
}

static void
cs48l32_clk32k_look(void)
{
	uint32_t before = 0, target = 0, readback = 0;
	uint32_t status = 0, error = 0;

	if (!cs48l32_read(CS48L32_CLK32K_1, &before)) {
		darwin_say("cs48l32: clk32k-src=3 diagnostic read failed\n");
		return;
	}
	target = (before & ~CS48L32_CLK32K_1_MASK) | CS48L32_CLK32K_1_VALUE;
	darwin_say("cs48l32: clk32k-src=3 diagnostic: register 0x%x before %#x, target %#x\n",
	    CS48L32_CLK32K_1, before, target);
	if (target != before && !cs48l32_write(CS48L32_CLK32K_1, target)) {
		darwin_say("cs48l32: clk32k-src=3 diagnostic write failed\n");
		return;
	}
	(void)cs48l32_read(CS48L32_CLK32K_1, &readback);
	for (unsigned attempt = 0; attempt < 50; attempt++) {
		(void)cs48l32_read(CS48L32_BOOT_STATUS, &status);
		if (status & CS48L32_BOOT_READY) {
			break;
		}
		sleep_ms(1);
	}
	(void)cs48l32_read(CS48L32_ERROR_STATUS, &error);
	darwin_say("cs48l32: clk32k-src=3 diagnostic: readback %#x, boot status %#x, error status %#x\n",
	    readback, status, error);
}

static void
cs48l32_power_off(void)
{
	restore_pins();
	if (clocks_started) {
		(void)darwin_cc_undo(&gcc_journal);
		clocks_started = false;
	}
	if (mclk_voted) {
		(void)cs48l32_mclk_vote(false);
	}
	cs48l32_va_off();
}

static const uint32_t cs48l32_dsp1_sram_ext_regs[] = {
	0x00017010u, 0x00017014u, 0x00017018u, 0x0001701cu,
	0x00017020u, 0x00017024u, 0x00017028u, 0x0001702cu,
	0x00017030u, 0x00017034u, 0x00017038u, 0x0001703cu,
	0x00017040u, 0x00017044u, 0x00017048u, 0x0001704cu,
	0x00017050u, 0x00017054u, 0x00017058u, 0x0001705cu,
	0x00017060u, 0x00017064u, 0x00017068u, 0x0001706cu,
	0x00017074u, 0x00017078u, 0x0001707cu, 0x00017080u,
	0x00017084u, 0x00017088u, 0x0001708cu, 0x00017090u,
	0x00017098u, 0x0001709cu, 0x000170a0u, 0x000170a4u,
	0x000170a8u, 0x000170acu, 0x000170b0u,
};

static const uint32_t cs48l32_dsp1_sram_power_regs[] = {
	0x0001700cu, 0x00017070u, 0x00017094u,
};

/*
 * The vendor tacna_dsp_memory_enable() sequence: enable the 39 SRAM extension bits first, then
 * bring each of the three power blocks up through 1 (retained) and 3 (on).  The vendor delays
 * between each write with udelay(1); sleep_us is close enough at this level and the real hardware
 * takes microseconds to settle.
 */
static bool
cs48l32_dsp_memory_power(bool on)
{
	if (on) {
		for (unsigned i = 0; i < sizeof(cs48l32_dsp1_sram_ext_regs) /
		    sizeof(cs48l32_dsp1_sram_ext_regs[0]); i++) {
			if (!cs48l32_write(cs48l32_dsp1_sram_ext_regs[i], 3)) {
				darwin_say("cs48l32: DSP1 SRAM ext register %#x did not accept 3\n",
				    cs48l32_dsp1_sram_ext_regs[i]);
				return false;
			}
		}
		for (unsigned i = 0; i < sizeof(cs48l32_dsp1_sram_power_regs) /
		    sizeof(cs48l32_dsp1_sram_power_regs[0]); i++) {
			uint32_t reg = cs48l32_dsp1_sram_power_regs[i];

			if (!cs48l32_write(reg, 1)) {
				darwin_say("cs48l32: DSP1 SRAM power register %#x did not accept 1\n", reg);
				(void)cs48l32_dsp_memory_power(false);
				return false;
			}
			sleep_us(1);
			if (!cs48l32_write(reg, 3)) {
				darwin_say("cs48l32: DSP1 SRAM power register %#x did not accept 3\n", reg);
				(void)cs48l32_dsp_memory_power(false);
				return false;
			}
			sleep_us(1);
		}
		darwin_say("cs48l32: DSP1 SRAM power enabled (%u ext, %u power registers)\n",
		    (unsigned)(sizeof(cs48l32_dsp1_sram_ext_regs) /
			sizeof(cs48l32_dsp1_sram_ext_regs[0])),
		    (unsigned)(sizeof(cs48l32_dsp1_sram_power_regs) /
			sizeof(cs48l32_dsp1_sram_power_regs[0])));
		return true;
	}

	for (unsigned i = 0; i < sizeof(cs48l32_dsp1_sram_power_regs) /
	    sizeof(cs48l32_dsp1_sram_power_regs[0]); i++) {
		(void)cs48l32_write(cs48l32_dsp1_sram_power_regs[i], 0);
	}
	for (unsigned i = 0; i < sizeof(cs48l32_dsp1_sram_ext_regs) /
	    sizeof(cs48l32_dsp1_sram_ext_regs[0]); i++) {
		(void)cs48l32_write(cs48l32_dsp1_sram_ext_regs[i], 0);
	}
	return true;
}

static uint32_t
cs48l32_le32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
	    (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static uint32_t
cs48l32_be32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 |
	    (uint32_t)bytes[2] << 8 | bytes[3];
}

/*
 * A WM_ADSP packed-region write permits one 32-bit raw word per register transaction.  The
 * vendor's cs48l32_spi_dsp1_regmap has reg_stride 4 and use_single_rw, and wm_adsp_load() sends
 * each raw 4-byte word unchanged after the 32-bit register address and its 32-bit padding.
 */
static bool
cs48l32_write_raw(uint32_t reg, const uint8_t bytes[4])
{
	uint8_t tx[12] = { 0 }, rx[12] = { 0 };

	tx[0] = (uint8_t)(reg >> 24);
	tx[1] = (uint8_t)(reg >> 16);
	tx[2] = (uint8_t)(reg >> 8);
	tx[3] = (uint8_t)reg;
	tx[8] = bytes[0];
	tx[9] = bytes[1];
	tx[10] = bytes[2];
	tx[11] = bytes[3];
	if (bitbang_mode) {
		return cs48l32_bitbang_transfer(tx, rx, sizeof(tx));
	}
	return cs48l32_geni_transfer(tx, rx, sizeof(tx));
}

static bool
cs48l32_write_block(uint32_t reg, const uint8_t *data, uint32_t length)
{
	uint32_t progress_step = length <= 65536 ? 4096 : 65536;

	if ((reg & 3u) != 0 || (length & 3u) != 0) {
		darwin_say("cs48l32: DSP1 raw write rejected: address %#x, length %u\n", reg, length);
		return false;
	}
	for (uint32_t sent = 0; sent < length; sent += 4) {
		bool written = false;

		for (unsigned attempt = 0; attempt < 3 && !written; attempt++) {
			written = cs48l32_write_raw(reg + sent, data + sent);
			if (!written) {
				darwin_say("cs48l32: DSP1 raw write retry %u at %#x + %u\n",
				    attempt + 1, reg, sent);
			}
		}
		if (!written) {
			darwin_say("cs48l32: DSP1 raw write stopped at %#x + %u\n", reg, sent);
			return false;
		}
		if (sent != 0 && sent % progress_step == 0) {
			darwin_say("cs48l32: DSP1 raw write progress %#x + %u / %u\n",
			    reg, sent, length);
		}
	}
	return true;
}

static bool
cs48l32_read_dsp_header(uint32_t words[10])
{
	for (unsigned i = 0; i < 10; i++) {
		if (!cs48l32_read(CS48L32_DSP1_XM + 4 * i, &words[i])) {
			darwin_say("cs48l32: DSP1 could not read the unpacked firmware header word %u\n", i);
			return false;
		}
	}
	return true;
}

/*
 * Validate the entire WMFW before touching DSP memory.  The Halo v3 file's memory blocks use
 * packed windows: XM and YM advance three bytes per DSP word, while PM advances five.  The
 * endpoints in the header are in DSP words, so the packed byte extents are three and five times
 * those numbers.  TX payloads must be whole 32-bit regmap values.
 */
static bool
cs48l32_dsp_validate_wmfw(const uint8_t *data, uint64_t size, uint32_t *header_length,
    uint32_t *region_count, uint64_t *memory_bytes)
{
	uint32_t header_len, xm_words, ym_words, pm_words, pos = 0, regions = 0;
	uint64_t written = 0;

	if (size < 40 || memcmp(data, "WMFW", 4) != 0) {
		darwin_say("cs48l32: DSP1 firmware is not a complete WMFW image\n");
		return false;
	}
	header_len = cs48l32_le32(data + 4);
	if (header_len < 40 || header_len > size || header_len > 0x1000) {
		darwin_say("cs48l32: DSP1 WMFW header length %u is invalid for %llu bytes\n",
		    header_len, (unsigned long long)size);
		return false;
	}
	if (data[10] != 4 || data[11] != 3) {
		darwin_say("cs48l32: DSP1 firmware core/version %u/%u is not Halo v3\n",
		    data[10], data[11]);
		return false;
	}
	xm_words = cs48l32_le32(data + 12);
	ym_words = cs48l32_le32(data + 16);
	pm_words = cs48l32_le32(data + 20);
	if (xm_words == 0 || ym_words == 0 || pm_words == 0 ||
	    (uint64_t)xm_words * 3 > 0x1000000 ||
	    (uint64_t)ym_words * 3 > 0x1000000 ||
	    (uint64_t)pm_words * 5 > 0x1000000) {
		darwin_say("cs48l32: DSP1 WMFW memory sizes XM %u YM %u PM %u are invalid\n",
		    xm_words, ym_words, pm_words);
		return false;
	}
	darwin_say("cs48l32: DSP1 WMFW header %u bytes, Halo v3, XM %u YM %u PM %u words\n",
	    header_len, xm_words, ym_words, pm_words);

	pos = header_len;
	while (pos < size) {
		uint32_t type, offset, length;
		uint64_t end;

		if (size - pos < 8) {
			darwin_say("cs48l32: DSP1 WMFW ends inside a region header at %u\n", pos);
			return false;
		}
		type = (uint32_t)data[pos + 3];
		offset = cs48l32_le32(data + pos) & 0xffffffu;
		length = cs48l32_le32(data + pos + 4);
		if (length > size - pos - 8) {
			darwin_say("cs48l32: DSP1 WMFW region %u at %u overruns the file\n", type, pos);
			return false;
		}
		switch (type) {
		case 0x10:
			end = (uint64_t)offset * 5 + length;
			if (length == 0 || (length & 3u) != 0 ||
			    end > (uint64_t)pm_words * 5) {
				darwin_say("cs48l32: DSP1 PM_PACKED region at %#x is out of bounds\n",
				    offset);
				return false;
			}
			written += length;
			regions++;
			break;
		case 0x11:
			end = (uint64_t)offset * 3 + length;
			if (length == 0 || (length & 3u) != 0 ||
			    end > (uint64_t)xm_words * 3) {
				darwin_say("cs48l32: DSP1 XM_PACKED region at %#x is out of bounds\n",
				    offset);
				return false;
			}
			written += length;
			regions++;
			break;
		case 0x12:
			end = (uint64_t)offset * 3 + length;
			if (length == 0 || (length & 3u) != 0 ||
			    end > (uint64_t)ym_words * 3) {
				darwin_say("cs48l32: DSP1 YM_PACKED region at %#x is out of bounds\n",
				    offset);
				return false;
			}
			written += length;
			regions++;
			break;
		case 0xf0:
			if (length == 0 || (length & 3u) != 0) {
				darwin_say("cs48l32: DSP1 ABSOLUTE region at %#x has invalid length %u\n",
				    offset, length);
				return false;
			}
			written += length;
			regions++;
			break;
		case 0xf2:
		case 0xfe:
		case 0xff:
			/* Algorithm metadata and text do not program DSP memory. */
			break;
		default:
			darwin_say("cs48l32: DSP1 WMFW skipped unknown region type %#x at %u\n",
			    type, pos);
			break;
		}
		pos += 8 + length;
	}
	if (pos != size) {
		darwin_say("cs48l32: DSP1 WMFW region walk ended at %u of %llu bytes\n",
		    pos, (unsigned long long)size);
		return false;
	}
	*header_length = header_len;
	*region_count = regions;
	*memory_bytes = written;
	return true;
}

static bool
cs48l32_dsp_load_wmfw(const uint8_t *data, uint64_t size, uint32_t *region_count,
    uint64_t *memory_bytes)
{
	uint32_t header_len, pos;
	uint64_t ignored;

	if (!cs48l32_dsp_validate_wmfw(data, size, &header_len, region_count, &ignored)) {
		return false;
	}
	*memory_bytes = 0;
	pos = header_len;
	while (pos < size) {
		uint32_t type = (uint32_t)data[pos + 3];
		uint32_t offset = cs48l32_le32(data + pos) & 0xffffffu;
		uint32_t length = cs48l32_le32(data + pos + 4);
		const uint8_t *payload = data + pos + 8;
		uint64_t address = 0;
		const char *name = NULL;

		switch (type) {
		case 0x10:
			address = CS48L32_DSP1_PM_PACKED + (uint64_t)offset * 5;
			name = "PM_PACKED";
			break;
		case 0x11:
			address = (CS48L32_DSP1_XM_PACKED + (uint64_t)offset * 3) & ~3ull;
			name = "XM_PACKED";
			break;
		case 0x12:
			address = (CS48L32_DSP1_YM_PACKED + (uint64_t)offset * 3) & ~3ull;
			name = "YM_PACKED";
			break;
		case 0xf0:
			address = offset;
			name = "ABSOLUTE";
			break;
		default:
			pos += 8 + length;
			continue;
		}
		if (address > UINT32_MAX) {
			darwin_say("cs48l32: DSP1 %s address %#llx does not fit the SPI map\n",
			    name, (unsigned long long)address);
			return false;
		}
		darwin_say("cs48l32: DSP1 write %s %s: %u bytes at %#llx\n", name,
		    type == 0xf0 ? "register" : "packed memory", length,
		    (unsigned long long)address);
		if (!cs48l32_write_block((uint32_t)address, payload, length)) {
			return false;
		}
		*memory_bytes += length;
		pos += 8 + length;
	}
	return true;
}

static void
cs48l32_dsp_status(const char *when)
{
	uint32_t status = 0, core = 0, reset = 0, scratch[4] = { 0 };

	(void)cs48l32_read(CS48L32_DSP1_STATUS, &status);
	(void)cs48l32_read(CS48L32_DSP1_CORE_CTL, &core);
	(void)cs48l32_read(CS48L32_DSP1_SOFT_RESET, &reset);
	for (unsigned i = 0; i < 4; i++) {
		(void)cs48l32_read(CS48L32_DSP1_SCRATCH(i), &scratch[i]);
	}
	darwin_say("cs48l32: DSP1 %s: status %#x, core %#x, reset %#x, "
	    "scratch %#x %#x %#x %#x\n", when, status, core, reset,
	    scratch[0], scratch[1], scratch[2], scratch[3]);
}

/*
 * boot-arg cs48l32_dsp=1 powers the CS48L32 DSP1 SRAM, validates and loads the Halo packed image,
 * and reads back its unpacked firmware header without starting the core. cs48l32_dsp=2 also starts
 * the core, reads the firmware scratch registers, and resets it before powering the codec off.
 */
static void
cs48l32_dsp_probe(int32_t dsp_mode)
{
	uint64_t size = 0, written = 0;
	uint32_t regions = 0, header_len = 0, header_words[10] = { 0 };
	const uint8_t *firmware = darwin_adsp_fw_file("cs48l32-dsp1-ctrl.wmfw", &size);

	if (firmware == NULL) {
		darwin_say("cs48l32: DSP1 firmware cs48l32-dsp1-ctrl.wmfw was not found\n");
		return;
	}
	darwin_say("cs48l32: DSP1 firmware pack entry: %llu bytes\n", (unsigned long long)size);
	if (!cs48l32_dsp_validate_wmfw(firmware, size, &header_len, &regions, &written)) {
		darwin_adsp_fw_free(firmware, size);
		return;
	}
	darwin_say("cs48l32: DSP1 firmware validated: %u regions, %llu memory bytes\n",
	    regions, (unsigned long long)written);
	(void)cs48l32_set_spi_hz(DSP_SPI_HZ);
	if (!cs48l32_dsp_memory_power(true)) {
		darwin_adsp_fw_free(firmware, size);
		return;
	}
	cs48l32_dsp_status("before load");
	written = 0;
	regions = 0;
	if (!cs48l32_dsp_load_wmfw(firmware, size, &regions, &written)) {
		darwin_say("cs48l32: DSP1 firmware load failed after %llu bytes\n",
		    (unsigned long long)written);
		(void)cs48l32_dsp_memory_power(false);
		darwin_adsp_fw_free(firmware, size);
		return;
	}
	darwin_adsp_fw_free(firmware, size);
	darwin_say("cs48l32: DSP1 firmware loaded: %u regions, %llu bytes\n", regions,
	    (unsigned long long)written);

	if (cs48l32_read_dsp_header(header_words)) {
		darwin_say("cs48l32: DSP1 unpacked header: "
		    "%08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
		    header_words[0], header_words[1], header_words[2], header_words[3],
		    header_words[4], header_words[5], header_words[6], header_words[7],
		    header_words[8], header_words[9]);
		darwin_say("cs48l32: DSP1 firmware id %#x version %#x, XM %#x/%#x YM %#x/%#x, "
		    "%u algorithms\n", header_words[3], header_words[4], header_words[5],
		    header_words[6], header_words[7], header_words[8], header_words[9]);
	}
	cs48l32_dsp_status("after load");

	if (dsp_mode >= 2) {
		uint32_t control = 0;

		if (cs48l32_read(CS48L32_DSP1_CORE_CTL, &control)) {
			(void)cs48l32_write(CS48L32_DSP1_CORE_CTL, control | 1u);
			sleep_ms(100);
			cs48l32_dsp_status("after core start");
			(void)cs48l32_write(CS48L32_DSP1_CORE_CTL, control & ~1u);
			(void)cs48l32_write(CS48L32_DSP1_SOFT_RESET, 1);
			sleep_ms(1);
			cs48l32_dsp_status("after core stop");
		}
	}
	(void)cs48l32_dsp_memory_power(false);
}

static bool
cs48l32_update_bits(uint32_t reg, uint32_t mask, uint32_t value, const char *name)
{
	uint32_t before, wanted, after;

	if (!cs48l32_read(reg, &before)) {
		darwin_say("cs48l32: %s: could not read register %#x\n", name, reg);
		return false;
	}
	wanted = (before & ~mask) | (value & mask);
	if (wanted != before && !cs48l32_write(reg, wanted)) {
		darwin_say("cs48l32: %s: write to register %#x failed\n", name, reg);
		return false;
	}
	if (!cs48l32_read(reg, &after) || (after & mask) != (wanted & mask)) {
		darwin_say("cs48l32: %s: register %#x wanted %#x in mask %#x, read back %#x\n", name, reg, wanted, mask, after);
		return false;
	}
	darwin_say("cs48l32: %s: register %#x = %#x (read back)\n", name, reg, after);
	return true;
}

static void
cs48l32_audio_pins_on(void)
{
	vm_offset_t codec_tlmm = tlmm;
	unsigned used = 3 + WIRED->audio_tx_lines;

	tlmm = audio_tlmm;
	for (unsigned i = 0; i < 5; i++) {
		save_pin_at(audio_tlmm, WIRED->audio_pins[i]);
	}
	for (unsigned i = 0; i < used; i++) {
		/* The codec masters BCLK and frame sync; the SoC receives both and receives SD0. */
		gpio_configure(WIRED->audio_pins[i], WIRED->audio_function, PULL_NONE, 8, false);
	}
	tlmm = codec_tlmm;
	darwin_say("cs48l32: tertiary MI2S pins MCLK/BCLK/FSYNC/SD0/SD1 %u/%u/%u/%u/%u active, %u TX line(s)\n",
	    WIRED->audio_pins[0], WIRED->audio_pins[1], WIRED->audio_pins[2], WIRED->audio_pins[3],
	    WIRED->audio_pins[4], WIRED->audio_tx_lines);
}

/* OEM startup: 19.2 MHz MCLK drives FLL1 at 49.152 MHz; SYSCLK1 uses 98.304 MHz for 48 kHz audio. */
static bool
cs48l32_audio_clock_on(void)
{
	uint32_t control, control6 = 0, status = 0;
	const uint32_t fll2_mask = 0xf04303ffu;
	const uint32_t fll2_value = 0x80410005u;
	const uint32_t fll4_mask = 0xffff33ffu;
	const uint32_t fll4_value = 0x21f03001u;

	if (WIRED->audio_mclk_hz != XO_HZ) {
		darwin_say("cs48l32: unsupported audio MCLK %u Hz, expected %u Hz\n", WIRED->audio_mclk_hz, XO_HZ);
		return false;
	}
	/* Enable the internal 32 kHz clock derived from MCLK1 (CS48L32_CLK_32K_EN | CS48L32_32K_MCLK1). */
	if (!cs48l32_update_bits(CS48L32_CLK32K_1, CS48L32_CLK32K_1_MASK, CS48L32_CLK32K_1_VALUE,
	    "32 kHz clock from MCLK1")) {
		return false;
	}
	if (!cs48l32_update_bits(CS48L32_FLL1_CONTROL1, 1u << 1, 1u << 1, "FLL1 hold") ||
	    !cs48l32_update_bits(CS48L32_FLL1_CONTROL2, fll2_mask, fll2_value, "FLL1 reference and ratio") ||
	    !cs48l32_update_bits(CS48L32_FLL1_CONTROL3, 0xffffffffu, 0x00190003u, "FLL1 fractional ratio") ||
	    !cs48l32_update_bits(CS48L32_FLL1_CONTROL4, fll4_mask, fll4_value, "FLL1 loop mode") ||
	    !cs48l32_update_bits(CS48L32_FLL1_CONTROL2, 0x0000f000u, 0, "FLL1 reference MCLK1")) {
		return false;
	}
	if (!cs48l32_update_bits(CS48L32_FLL1_CONTROL1, 1u, 1u, "FLL1 enable") ||
	    !cs48l32_update_bits(CS48L32_FLL1_CONTROL2, 1u << 27, 1u << 27, "FLL1 lock detect")) {
		return false;
	}
	if (!cs48l32_read(CS48L32_FLL1_CONTROL1, &control) || !cs48l32_write(CS48L32_FLL1_CONTROL1, control | (1u << 2))) {
		darwin_say("cs48l32: FLL1 configuration update could not be requested\n");
		return false;
	}
	if (!cs48l32_update_bits(CS48L32_FLL1_CONTROL1, 1u << 1, 0, "FLL1 release hold")) {
		return false;
	}
	for (unsigned attempt = 0; attempt < 100; attempt++) {
		if (cs48l32_read(CS48L32_IRQ1_STS_6, &status) && (status & CS48L32_FLL1_LOCK)) {
			break;
		}
		sleep_ms(1);
	}
	if (!(status & CS48L32_FLL1_LOCK)) {
		(void)cs48l32_read(CS48L32_FLL1_CONTROL6, &control6);
		darwin_say("cs48l32: FLL1 did not lock: IRQ1_STS_6 %#x, FLL1_CONTROL6 %#x\n",
		    status, control6);
		return false;
	}
	darwin_say("cs48l32: FLL1 locked: IRQ1_STS_6 %#x\n", status);
	if (!cs48l32_update_bits(CS48L32_SYSTEM_CLOCK1, 0x0000871fu, 0x00000404u,
	    "SYSCLK1 at 98.304 MHz from FLL1") ||
	    !cs48l32_update_bits(CS48L32_SYSTEM_CLOCK1, 0x40u, 0x40u, "SYSCLK1 enabled")) {
		return false;
	}
	for (unsigned attempt = 0; attempt < 50; attempt++) {
		if (cs48l32_read(CS48L32_SYSTEM_CLOCK2, &status) && ((status >> 8) & 7u) == 4u) {
			darwin_say("cs48l32: FLL1 locked, SYSCLK1 status %#x\n", status);
			return true;
		}
		sleep_ms(1);
	}
	darwin_say("cs48l32: SYSCLK1 did not report 98.304 MHz, status %#x\n", status);
	return false;
}

static bool
cs48l32_asp1_capture_on(void)
{
	const uint32_t input_control = (1u << 1);
	const uint32_t input_cfg_mask = 0x3000f805u;
	const uint32_t input_cfg = 0;
	const uint32_t input_volume_mask = 0x10ff017eu;
	const uint32_t input_volume = (0x80u << 16) | (0x52u << 1);
	const uint32_t asp_control2_mask = 0xffff0755u;
	const uint32_t asp_control2 = (16u << 24) | (16u << 16) | (2u << 8) | (1u << 4) | 1u;
	const uint32_t asp_mixer_mask = 0x00fe01ffu;
	const uint32_t asp_mixer = (0x40u << 17) | 0x10u;

	if (!cs48l32_update_bits(CS48L32_SAMPLE_RATE1, 0x1fu, 3u, "48 kHz sample rate") ||
	    !cs48l32_update_bits(CS48L32_ASP1_CONTROL1, 0x3fu, 27u, "ASP1 BCLK at 1.536 MHz") ||
	    !cs48l32_update_bits(CS48L32_ASP1_CONTROL2, asp_control2_mask, asp_control2,
	    "ASP1 I2S, codec clock master, 16-bit words") ||
	    !cs48l32_update_bits(CS48L32_ASP1_DATA1, 0x3fu, 16u, "ASP1 transmit word length") ||
	    !cs48l32_update_bits(CS48L32_ASP1_DATA5, 0x3fu, 16u, "ASP1 receive word length") ||
	    !cs48l32_update_bits(CS48L32_ASP1_CONTROL3, 3u, 0, "ASP1 DOUT not high-impedance") ||
	    !cs48l32_update_bits(CS48L32_ASP1TX1_INPUT1, asp_mixer_mask, asp_mixer, "ASP1TX1 input from IN1L") ||
	    !cs48l32_update_bits(CS48L32_ASP1TX2_INPUT1, asp_mixer_mask, asp_mixer, "ASP1TX2 input from IN1L") ||
	    !cs48l32_update_bits(CS48L32_CHARGE_PUMP1, 3u, 1u, "regulated microphone bias supply") ||
	    !cs48l32_update_bits(CS48L32_MICBIAS_CTRL1, (1u << 15) | 1u, (1u << 15) | 1u,
	    "MICBIAS1 2.8 V with external capacitor") ||
	    !cs48l32_update_bits(CS48L32_MICBIAS_CTRL5, 1u, 1u, "MICBIAS1A output") ||
	    !cs48l32_update_bits(CS48L32_INPUT1_CONTROL1, 1u, 0, "IN1 analog mode") ||
	    !cs48l32_update_bits(CS48L32_IN1L_CONTROL1, input_cfg_mask, input_cfg, "IN1L differential input, sample rate 1") ||
	    !cs48l32_update_bits(CS48L32_IN1L_CONTROL2, input_volume_mask, input_volume,
	    "IN1L analog and digital gain from the handset mixer path")) {
		return false;
	}
	sleep_ms(2);
	if (!cs48l32_update_bits(CS48L32_ADC1L_CONTROL1, 2u, 2u, "IN1L ADC calibration force") ||
	    !cs48l32_update_bits(CS48L32_INPUT_CONTROL, input_control, input_control, "IN1L ADC enabled")) {
		return false;
	}
	sleep_us(250);
	if (!cs48l32_update_bits(CS48L32_ADC1L_CONTROL1, 2u, 0, "IN1L ADC calibration complete") ||
	    !cs48l32_update_bits(CS48L32_IN1L_CONTROL2, 0x10000000u, 0, "IN1L unmuted") ||
	    !cs48l32_update_bits(CS48L32_ASP1_ENABLES1, 3u, 3u, "ASP1TX1 and ASP1TX2 enabled")) {
		return false;
	}
	if (!cs48l32_write(CS48L32_INPUT_CONTROL3, 0x20000000u)) {
		darwin_say("cs48l32: IN1L volume latch write failed\n");
		return false;
	}
	/* Route the codec's own GPIO3..GPIO6 pins to the ASP1 interface (vendor tacna_mux_funcs: asp1 = 0). */
	for (uint32_t reg = CS48L32_GPIO3_CTRL1; reg <= CS48L32_GPIO6_CTRL1; reg += 4) {
		if (!cs48l32_update_bits(reg, CS48L32_GPIO_FN_MASK, CS48L32_GPIO_FN_ASP1,
		    "codec GPIO to ASP1 function")) {
			return false;
		}
	}
	darwin_say("cs48l32: ASP1TX1 captures IN1L as mono 48 kHz / 16-bit I2S, data on SD0 (codec GPIO3-6 = ASP1)\n");
	return true;
}

static bool
cs48l32_mic_dsp_start(void)
{
	uint64_t size = 0, written = 0;
	uint32_t regions = 0, header_len = 0, header[10] = { 0 }, control = 0;
	const uint8_t *firmware = darwin_adsp_fw_file("cs48l32-dsp1-ctrl.wmfw", &size);

	if (firmware == NULL || !cs48l32_dsp_validate_wmfw(firmware, size, &header_len, &regions, &written)) {
		darwin_say("cs48l32: DSP1 microphone firmware is missing or malformed\n");
		if (firmware != NULL) {
			darwin_adsp_fw_free(firmware, size);
		}
		return false;
	}
	if (!cs48l32_dsp_memory_power(true)) {
		darwin_adsp_fw_free(firmware, size);
		return false;
	}
	mic_dsp_memory_on = true;
	written = 0;
	regions = 0;
	if (!cs48l32_dsp_load_wmfw(firmware, size, &regions, &written)) {
		darwin_say("cs48l32: DSP1 microphone firmware load failed after %llu bytes\n", (unsigned long long)written);
		darwin_adsp_fw_free(firmware, size);
		return false;
	}
	darwin_adsp_fw_free(firmware, size);
	if (!cs48l32_read_dsp_header(header) || header[3] != 0x0013f003u || !cs48l32_read(CS48L32_DSP1_CORE_CTL, &control) ||
	    !cs48l32_write(CS48L32_DSP1_CORE_CTL, control | 1u)) {
		darwin_say("cs48l32: DSP1 microphone firmware header or core start failed\n");
		return false;
	}
	mic_dsp_running = true;
	sleep_ms(100);
	cs48l32_dsp_status("microphone core running");
	if (!cs48l32_read(CS48L32_DSP1_CORE_CTL, &control) || !(control & 1u)) {
		darwin_say("cs48l32: DSP1 did not remain enabled for capture\n");
		return false;
	}
	darwin_say("cs48l32: DSP1 microphone firmware running: %u regions, %llu bytes\n", regions,
	    (unsigned long long)written);
	return true;
}

static void
cs48l32_mic_dsp_stop(void)
{
	uint32_t control = 0;

	if (mic_dsp_running) {
		if (cs48l32_read(CS48L32_DSP1_CORE_CTL, &control)) {
			(void)cs48l32_write(CS48L32_DSP1_CORE_CTL, control & ~1u);
		}
		(void)cs48l32_write(CS48L32_DSP1_SOFT_RESET, 1u);
		sleep_ms(1);
		mic_dsp_running = false;
	}
	if (mic_dsp_memory_on) {
		(void)cs48l32_dsp_memory_power(false);
		mic_dsp_memory_on = false;
	}
}

/*
 * Read-only firmware probe: the loader's FirmwarePack is built from the patterns in the
 * payload's "firmware" entry.  These files are on the phone's /vendor/firmware; reading them
 * here proves the kernel can reach them before the CS48L32 DSP1 or CS35L41 protection loader
 * starts using them.
 */
static void
cs48l32_fw_look(void)
{
	static const char *const names[] = {
		"cs48l32-dsp1-ctrl.wmfw",
		"cs35l41-dsp1-spk-prot-left.wmfw",
		"cs35l41-dsp1-spk-prot-right.wmfw",
		"cs35l41-dsp1-spk-prot-left.bin",
		"cs35l41-dsp1-spk-prot-right.bin",
		"cs35l41-dsp1-spk-dt-music.bin",
		"cs35l41-dsp1-diag.wmfw",
	};

	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		uint64_t size = 0;
		const uint8_t *data = darwin_adsp_fw_file(names[i], &size);

		if (data == NULL) {
			darwin_say("cs48l32: firmware %s: not found in FirmwarePack\n", names[i]);
			continue;
		}
		uint32_t magic = size >= 4 ? (uint32_t)data[0] | (uint32_t)data[1] << 8 |
		    (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24 : 0;

		darwin_say("cs48l32: firmware %s: %llu bytes, magic %#x\n", names[i],
		    (unsigned long long)size, magic);
		darwin_adsp_fw_free(data, size);
	}
	darwin_say("cs48l32: firmware look finished; no codec register was touched\n");
}

void
darwin_cs48l32_init(void)
{
	int32_t asked = 0;
	int32_t status_look = 0;
	int32_t fw_look = 0;
	int32_t dsp_mode = 0;

	if (!darwin_board_has(DARWIN_HAS_CODEC_CS48L32)) {
		return;
	}
	/* boot-arg cs48l32_fw_look=1 reads the Cirrus firmware files from the loader's pack and logs their sizes. */
	if (PE_parse_boot_argn("cs48l32_fw_look", &fw_look, sizeof(fw_look)) && fw_look != 0) {
		cs48l32_fw_look();
		return;
	}
	if (!PE_parse_boot_argn("cs48l32", &asked, sizeof(asked)) || asked == 0) {
		return;
	}
	if (asked != -1 && asked != 1 && asked != 2 && asked != 3 && asked != 4 && asked != 5) {
		darwin_say("cs48l32: unsupported cs48l32=%d "
		    "(use -1 to look, 1 to identify, 2 for swapped data, 3 for active-high reset, 4 for inverted GENI CS, or 5 for GPIO CS)\n", asked);
		return;
	}
	transfer_status_look = PE_parse_boot_argn("cs48l32_transfer_look", &status_look, sizeof(status_look)) &&
	    (status_look >= 1 && status_look <= 3);
	geni_id_look = transfer_status_look && status_look >= 2;
	geni_clk32k_look = transfer_status_look && status_look == 3;
	if (!PE_parse_boot_argn("cs48l32_dsp", &dsp_mode, sizeof(dsp_mode))) {
		dsp_mode = 0;
	}
	if (darwin_board()->pins.tlmm == 0 || darwin_board()->clocks.gcc == 0) {
		darwin_say("cs48l32: disabled: the SoC file has no pins { } or clocks { }\n");
		return;
	}

	tlmm = ml_io_map(darwin_board()->pins.tlmm + WIRED->tlmm_offset, TLMM_SIZE);
	gcc = ml_io_map(darwin_board()->clocks.gcc, GCC_SIZE);
	if (tlmm == 0 || gcc == 0) {
		darwin_say("cs48l32: the pin controller or clock controller could not be mapped\n");
		return;
	}
	if (asked == -1) {
		cs48l32_look();
		return;
	}

	cs48l32_pins_save();
	reset_active_high = asked == 3;
	cs48l32_hold_reset();
	(void)cs48l32_va_on();
	if (!cs48l32_mclk_vote(true)) {
		cs48l32_power_off();
		return;
	}
	darwin_say("cs48l32: serial engine %#x, SPI pins %u/%u/%u/%u, reset gpio%u\n",
	    WIRED->serial_engine, WIRED->pins[0], WIRED->pins[1], WIRED->pins[2], WIRED->pins[3],
	    WIRED->reset);
	if (!codec_clocks_on()) {
		cs48l32_power_off();
		return;
	}
	se = ml_io_map(WIRED->serial_engine, SE_SIZE);
	if (se == 0) {
		darwin_say("cs48l32: the serial engine could not be mapped\n");
		cs48l32_power_off();
		return;
	}
	if (asked == 2) {
		bitbang_mode = true;
		bitbang_swap_data = true;
		cs48l32_bitbang_pins_on();
		cs48l32_release_reset();
		darwin_say("cs48l32: diagnostic cs48l32=2: GPIO SPI with MOSI gpio%u and MISO gpio%u\n",
		    WIRED->pins[0], WIRED->pins[1]);
		uint32_t id, revision, otp;
		bool matched = cs48l32_identify(&id, &revision, &otp);
		darwin_say("cs48l32: probe finished: codec %s via GPIO SPI swapped data; restoring pins and clocks\n",
		    matched ? "identified" : "not identified");
		cs48l32_power_off();
		return;
	}
	geni_cs_inverted = asked == 4;
	geni_manual_cs = asked == 5;
	const char *problem = geni_spi_init(SPI_HZ);
	if (problem != NULL) {
		darwin_say("cs48l32: GENI SPI is unavailable: %s (firmware %#x, interface %#x)\n",
		    problem, rd(GENI_FW_REVISION_RO), rd(GENI_IF_DISABLE_RO));
		cs48l32_power_off();
		return;
	}
	uint32_t divider = (rd(GENI_SER_M_CLK_CFG) >> 4) & 0xfff;
	darwin_say("cs48l32: GENI SPI firmware %#x, source %u Hz, select %u, divider %u, actual %u Hz\n",
	    rd(GENI_FW_REVISION_RO), se_source_hz, se_clock_select, divider,
	    divider ? se_source_hz / divider : 0);
	if (geni_cs_inverted) {
		wr(SPI_DEMUX_OUTPUT_INV, rd(SPI_DEMUX_OUTPUT_INV) ^ 1u);
		darwin_say("cs48l32: diagnostic cs48l32=4: GENI CS output invert=%#x\n",
		    rd(SPI_DEMUX_OUTPUT_INV));
	}
	if (geni_manual_cs) {
		darwin_say("cs48l32: diagnostic cs48l32=5: GPIO CS with GENI data and clock\n");
	}

	cs48l32_pins_on();
	darwin_say("cs48l32: reset released: gpio%u cfg %#x/io %#x\n",
	    WIRED->reset, rd(GPIO_CFG(WIRED->reset)), rd(GPIO_IO(WIRED->reset)) & 3);
	uint32_t id, revision, otp;
	bool matched = cs48l32_identify(&id, &revision, &otp);
	if (matched && geni_clk32k_look && !bitbang_mode) {
		cs48l32_clk32k_look();
	}
	if (!matched) {
		bitbang_mode = true;
		darwin_say("cs48l32: GENI SPI did not identify the codec; retrying through GPIO SPI mode 0\n");
		cs48l32_bitbang_pins_on();
		matched = cs48l32_identify(&id, &revision, &otp);
	}
	if (matched && dsp_mode >= 1) {
		cs48l32_dsp_probe(dsp_mode);
	}
	darwin_say("cs48l32: probe finished: codec %s via %s; restoring pins and clocks\n",
	    matched ? "identified" : "not identified",
	    bitbang_mode ? "GPIO SPI mode 0" : "GENI SPI");
	cs48l32_power_off();
}

bool
darwin_cs48l32_mic_up(void)
{
	const char *problem;
	uint32_t id = 0, revision = 0, otp = 0;

	if (mic_path_active) {
		return true;
	}
	if (!darwin_board_has(DARWIN_HAS_CODEC_CS48L32) || WIRED->audio_tlmm_offset == 0 ||
	    WIRED->audio_mclk_hz == 0 || WIRED->audio_mi2s > 4 || WIRED->audio_tx_lines == 0 ||
	    WIRED->audio_tx_lines > 2) {
		darwin_say("cs48l32: microphone path disabled: board.dts has no complete CS48L32 MI2S capture wiring\n");
		return false;
	}
	if (darwin_board()->pins.tlmm == 0 || darwin_board()->clocks.gcc == 0) {
		darwin_say("cs48l32: microphone path disabled: SoC TLMM or GCC is not described\n");
		return false;
	}
	tlmm = ml_io_map(darwin_board()->pins.tlmm + WIRED->tlmm_offset, TLMM_SIZE);
	audio_tlmm = ml_io_map(darwin_board()->pins.tlmm + WIRED->audio_tlmm_offset, TLMM_SIZE);
	gcc = ml_io_map(darwin_board()->clocks.gcc, GCC_SIZE);
	if (tlmm == 0 || audio_tlmm == 0 || gcc == 0) {
		darwin_say("cs48l32: microphone path could not map codec/audio pins or GCC\n");
		return false;
	}
	saved_count = 0;
	reset_active_high = false;
	bitbang_mode = false;
	bitbang_swap_data = false;
	geni_cs_inverted = false;
	geni_manual_cs = false;
	transfer_status_look = false;
	geni_id_look = false;
	geni_clk32k_look = false;
	boot_configured = false;
	cs48l32_pins_save();
	cs48l32_hold_reset();
	if (!cs48l32_va_on() || !cs48l32_mclk_vote(true) || !codec_clocks_on()) {
		darwin_say("cs48l32: microphone path power or QUP clock setup failed\n");
		goto fail;
	}
	se = ml_io_map(WIRED->serial_engine, SE_SIZE);
	if (se == 0) {
		darwin_say("cs48l32: microphone path could not map QUP0 SE3\n");
		goto fail;
	}
	problem = geni_spi_init(SPI_HZ);
	if (problem != NULL) {
		darwin_say("cs48l32: microphone path GENI SPI setup failed: %s\n", problem);
		goto fail;
	}
	cs48l32_pins_on();
	if (!cs48l32_identify(&id, &revision, &otp)) {
		darwin_say("cs48l32: microphone path could not identify the codec\n");
		goto fail;
	}
	cs48l32_audio_pins_on();
	if (!cs48l32_set_spi_hz(DSP_SPI_HZ) || !cs48l32_audio_clock_on() || !cs48l32_mic_dsp_start() ||
	    !cs48l32_asp1_capture_on()) {
		darwin_say("cs48l32: microphone ASP1/MI2S bring-up failed\n");
		goto fail;
	}
	mic_path_active = true;
	darwin_say("cs48l32: microphone path active on ASP1TX1 -> MI2S%u TX SD0\n", WIRED->audio_mi2s);
	return true;

fail:
	cs48l32_mic_dsp_stop();
	if (saved_count != 0) {
		cs48l32_hold_reset();
	}
	cs48l32_power_off();
	return false;
}

void
darwin_cs48l32_mic_down(void)
{
	if (!mic_path_active) {
		return;
	}
	(void)cs48l32_update_bits(CS48L32_ASP1_ENABLES1, 3u, 0, "ASP1TX1 and ASP1TX2 disabled");
	(void)cs48l32_update_bits(CS48L32_IN1L_CONTROL2, 0x10000000u, 0x10000000u, "IN1L muted");
	(void)cs48l32_update_bits(CS48L32_INPUT_CONTROL, 1u << 1, 0, "IN1L ADC disabled");
	(void)cs48l32_update_bits(CS48L32_MICBIAS_CTRL5, 1u, 0, "MICBIAS1A off");
	(void)cs48l32_update_bits(CS48L32_MICBIAS_CTRL1, 1u, 0, "MICBIAS1 off");
	(void)cs48l32_update_bits(CS48L32_CHARGE_PUMP1, 3u, 2u, "microphone charge pump off");
	cs48l32_mic_dsp_stop();
	cs48l32_hold_reset();
	cs48l32_power_off();
	mic_path_active = false;
	darwin_say("cs48l32: microphone ASP1/MI2S path stopped, codec reset, pins and clocks restored\n");
}
