/*
 * Two Cirrus Logic CS35L41 speaker amplifiers on the shared GENI SPI bus of the Meizu 16s (M1971).
 *
 * The wiring comes from the M1971 live FDT:
 *   - serial engine at 0xa80000 (QUP1 SE0, logical QUP8), with the four data/clock pins on gpio88..91 as qup8;
 *   - the second amplifier's chip select on gpio95 as qup_l4;
 *   - shared active-low reset on gpio93 and interrupts on gpio97 and gpio125;
 *   - both amplifiers' VA supply is PM8150 S4 at 1.8 V and VP is the always-on audio VSYS rail.
 *
 * Their register transport is the Linux/vendor CS35L41 SPI format: a 32-bit big-endian register
 * address, 16 padding bits and a 32-bit big-endian value. A read sets bit 31 in the register word.
 * Register 0 is DEVID (0x35a40 for CS35L41, 0x35b40 for CS35L41R) and register 4 is REVID.
 *
 * cs35l41=-1  looks only: reads the GCC and pin registers, without mapping the serial engine,
 *             switching any clock, resetting either amplifier or sending a byte.
 * cs35l41=1   switches the engine's clocks on, resets both amplifiers together, reads each one's
 *             DEVID, REVID and the registers that matter to playback, then puts the pins, clocks
 *             and reset line back as found. If the GENI FIFO path fails, it retries through GPIO
 *             SPI mode 0 before giving up.
 * cs35l41=2   ... and initializes both amplifiers (errata, OTP, boost) without enabling the output.
 *             Every critical write is read back, then the pins, clocks and supply are restored.
 *
 * The playback path (sound=3 and sound=4 on M1971) keeps the SPI bus up through
 * darwin_cs35l41_prepare(), configures the codec as an I2S slave at 48 kHz / 16-bit from the
 * QUAT_MI2S_RX clock in darwin_cs35l41_start(), and enables the amplifier with the vendor's
 * PU/PD register sequences. This is the direct ASP path: no DSP firmware is required.
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <libkern/OSByteOrder.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/board/input.h>
#include <sys/board/audio.h>
#include <sys/systm.h>

#include "kernel.h"
#include "board.h"
#include "log.h"
#include "cs35l41_otp.h"
#define DARWIN_MMIO_SYNC
#include "mmio.h"
#include "time.h"
#include "qcom_cc.h"
#include "qcom_vreg.h"

static vm_offset_t tlmm, gcc, se;
#define DARWIN_TLMM tlmm
#include "tlmm.h"

#define WIRED (&darwin_board()->speaker_cs35l41)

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
#define SPI_HZ                  4000000u
#define SE_SIZE                 0x4000UL

#define CS35L41_DEVID           0x00000000u
#define CS35L41_REVID           0x00000004u
#define CS35L41_BOOT_STATUS     0x0001001cu
#define CS35L41_BOOT_READY      (1u << 1)
#define CS35L41_ERROR_STATUS    0x00010018u
#define CS35L41_ID              0x00035a40u
#define CS35L41R_ID             0x00035b40u
#define CS35L41_READ            0x80000000u
#define CS35L41_VA_MV           1800u
#define RSC_SIZE                0x10000UL

#define CS35L41_OTPID           0x00000010u
#define CS35L41_TEST_KEY_CTL    0x00000040u
#define CS35L41_OTP_MEM0        0x00000400u
#define CS35L41_PWR_CTRL1       0x00002014u
#define CS35L41_PWR_CTRL2       0x00002018u
#define CS35L41_PWR_CTRL3       0x0000201cu
#define CS35L41_GPIO_PAD_CONTROL 0x0000242cu
#define CS35L41_PLL_CLK_CTRL    0x00002c04u
#define CS35L41_GLOBAL_CLK_CTRL 0x00002c0cu
#define CS35L41_BSTCVRT_VCTRL1  0x00003800u
#define CS35L41_BSTCVRT_PEAK_CUR 0x00003808u
#define CS35L41_BSTCVRT_COEFF   0x00003810u
#define CS35L41_BSTCVRT_SLOPE_LBST 0x00003814u
#define CS35L41_BSTCVRT_DCM_CTRL 0x0000381cu
#define CS35L41_SP_ENABLES      0x00004800u
#define CS35L41_SP_FORMAT       0x00004808u
#define CS35L41_SP_FRAME_RX_SLOT 0x00004820u
#define CS35L41_SP_RX_WL        0x00004840u
#define CS35L41_DAC_PCM1_SRC    0x00004c00u
#define CS35L41_DSP1_RX1_SRC    0x00004c40u
#define CS35L41_DSP1_RX2_SRC    0x00004c44u
#define CS35L41_AMP_DIG_VOL_CTRL 0x00006000u
#define CS35L41_AMP_GAIN_CTRL   0x00006c04u
#define CS35L41_IRQ1_STATUS1    0x00010010u
#define CS35L41_IRQ1_STATUS3    0x00010018u
#define CS35L41_IRQ1_STATUS4    0x0001001cu
#define CS35L41_IRQ1_MASK1      0x00010110u
#define CS35L41_GPIO2_CTRL1     0x0001100cu

#define CS35L41_GLOBAL_EN       0x00000001u
#define CS35L41_AMP_EN          0x00000001u
#define CS35L41_BST_EN_MASK     0x00000030u
#define CS35L41_BST_EN_DEFAULT  0x00000020u
#define CS35L41_CLASSH_EN       0x00000010u

#define CS35L41_GPIO_DIR        0x80000000u
#define CS35L41_GPIO_POL        0x00001000u
#define CS35L41_GPIO2_CTRL_MASK 0x07000000u
#define CS35L41_GPIO2_CTRL_INTR 0x04000000u

#define CS35L41_PLL_OPENLOOP    0x00000800u
#define CS35L41_PLL_CLK_EN      0x00000010u
#define CS35L41_PLL_CLK_SEL     0x00000007u
#define CS35L41_PLL_REFCLK_MASK 0x000007e0u
#define CS35L41_PLL_REFCLK_1M536 (0x1bu << 5)
#define CS35L41_GLOBAL_FS_MASK  0x0000001fu
#define CS35L41_GLOBAL_FS_48K   0x00000003u

#define CS35L41_ASP_FMT_MASK    0x00000700u
#define CS35L41_ASP_FMT_I2S     0x00000200u
#define CS35L41_ASP_WIDTH_RX_MASK 0xff000000u
#define CS35L41_ASP_WIDTH_16    0x10000000u
#define CS35L41_SP_SLAVE_BITS   0x00000055u  /* SCLK/LRCLK master, inversion bits */
#define CS35L41_SP_FORMAT_16_I2S (CS35L41_ASP_WIDTH_16 | CS35L41_ASP_FMT_I2S)
#define CS35L41_SP_FORMAT_MASK  (CS35L41_ASP_WIDTH_RX_MASK | CS35L41_ASP_FMT_MASK | CS35L41_SP_SLAVE_BITS)
#define CS35L41_RX_WL_16        0x00000010u
#define CS35L41_RX_SLOTS_LEFT   0x00000100u  /* ASPRX1 = slot 0, ASPRX2 = slot 1 */
#define CS35L41_RX_SLOTS_RIGHT  0x00000001u  /* ASPRX1 = slot 1, ASPRX2 = slot 0 */
#define CS35L41_RX_SLOTS_MASK   0x00003f3fu
#define CS35L41_SP_ENABLE_RX    0x00030000u  /* ASPRX1 and ASPRX2 */
#define CS35L41_DAC_SRC_ASP     0x00000008u
#define CS35L41_DAC_SRC_DSP     0x00000032u

#define CS35L41_AMP_VOL_MASK    0x00003ff8u  /* digital volume, bits 13:3, eighths of a dB below full scale */
#define CS35L41_AMP_VOL_MUTE    0x00000400u
#define CS35L41_AMP_VOL_FIELD(v) (((v) & 0x7ffu) << 3)

#define CS35L41_IRQ_MASK_DEFAULT 0x7ffcfe3fu
#define CS35L41_IRQ1_FATAL       (0x80000000u | 0x00020000u | 0x00000100u | 0x00000040u | 0x00000080u)

static struct darwin_cc gcc_cc = { .name = "gcc" };
static struct darwin_cc_journal gcc_journal;
static uint32_t se_source_hz, se_clock_select;
static struct darwin_vreg va_supply;
static vm_offset_t va_rsc;

#define GENI_SPI_NAME "cs35l41"
#include "geni_spi.h"

struct saved_pin {
	unsigned pin;
	uint32_t cfg, io;
};

static struct saved_pin saved[6];
static unsigned saved_count;
static bool clocks_started;
static bool bitbang_mode;

struct cs35l41_reg_pair {
	uint32_t reg, value;
};

/* The vendor's REVA0 and REVB0 errata sequences, from the M1971 audio_cs35l41.ko. */
static const struct cs35l41_reg_pair reva0_errata[] = {
	{ CS35L41_TEST_KEY_CTL, 0x00005555u },
	{ CS35L41_TEST_KEY_CTL, 0x0000aaaau },
	{ 0x00003854u, 0x05180240u },
	{ 0x00004100u, 0x00000000u },
	{ 0x00004310u, 0x00000000u },
	{ 0x00004400u, 0x00000000u },
	{ 0x00007418u, 0x9091a1c8u },
	{ 0x00003014u, 0x0200ee0eu },
	{ CS35L41_BSTCVRT_DCM_CTRL, 0x00000051u },
	{ 0x00000054u, 0x00000004u },
	{ 0x00010318u, 0x00000000u },
	{ 0x00010b18u, 0x00000000u },
	{ 0x02bc20e0u, 0x00000000u },
	{ 0x02bc2020u, 0x00000000u },
	{ 0x00004854u, 0x01010000u },
	{ CS35L41_TEST_KEY_CTL, 0x0000ccccu },
	{ CS35L41_TEST_KEY_CTL, 0x00003333u },
};

static const struct cs35l41_reg_pair revb0_errata[] = {
	{ CS35L41_TEST_KEY_CTL, 0x00005555u },
	{ CS35L41_TEST_KEY_CTL, 0x0000aaaau },
	{ 0x00004100u, 0x00000000u },
	{ 0x00004310u, 0x00000000u },
	{ 0x00004400u, 0x00000000u },
	{ CS35L41_BSTCVRT_DCM_CTRL, 0x00000051u },
	{ 0x02bc20e0u, 0x00000000u },
	{ 0x02bc2020u, 0x00000000u },
	{ 0x00004854u, 0x01010000u },
	{ CS35L41_TEST_KEY_CTL, 0x0000ccccu },
	{ CS35L41_TEST_KEY_CTL, 0x00003333u },
};

static const struct cs35l41_reg_pair pup_patch[] = {
	{ CS35L41_TEST_KEY_CTL, 0x00000055u },
	{ CS35L41_TEST_KEY_CTL, 0x000000aau },
	{ 0x00002084u, 0x002f1aa0u },
	{ CS35L41_TEST_KEY_CTL, 0x000000ccu },
	{ CS35L41_TEST_KEY_CTL, 0x00000033u },
};

static const struct cs35l41_reg_pair pdn_patch[] = {
	{ CS35L41_TEST_KEY_CTL, 0x00000055u },
	{ CS35L41_TEST_KEY_CTL, 0x000000aau },
	{ 0x00002084u, 0x002f1aa3u },
	{ CS35L41_TEST_KEY_CTL, 0x000000ccu },
	{ CS35L41_TEST_KEY_CTL, 0x00000033u },
};

static const uint8_t cs35l41_bst_k1[4][5] = {
	{ 0x24, 0x32, 0x32, 0x4f, 0x57 },
	{ 0x24, 0x32, 0x32, 0x4f, 0x57 },
	{ 0x40, 0x32, 0x32, 0x4f, 0x57 },
	{ 0x40, 0x32, 0x32, 0x4f, 0x57 },
};

static const uint8_t cs35l41_bst_k2[4][5] = {
	{ 0x24, 0x49, 0x66, 0xa3, 0xea },
	{ 0x24, 0x49, 0x66, 0xa3, 0xea },
	{ 0x48, 0x49, 0x66, 0xa3, 0xea },
	{ 0x48, 0x49, 0x66, 0xa3, 0xea },
};

static const uint8_t cs35l41_bst_slope[4] = { 0x75, 0x6b, 0x3b, 0x28 };

#define CS35L41_CHIPS 2

struct cs35l41_chip {
	bool present;
	bool prepared;
	bool started;
	uint32_t id, revision, otp_id;
	uint32_t status1;
};

static struct cs35l41_chip amplifiers[CS35L41_CHIPS];
static bool amplifier_bus_up;
static bool amplifiers_prepared;
static bool amplifiers_started;
static bool amplifiers_broken;
static uint32_t amplifier_volume = CS35L41_AMP_VOL_MUTE;
static bool prot_enabled;        /* boot-arg cs35l41_prot=1..3 asked for the DSP1 protection path */
static uint32_t prot_running_mask; /* bitmask of amplifiers whose DSP1 core is running CSPL */
static uint32_t prot_mode;       /* what cs35l41_prot asked for: 1 load, 2 run mailbox, 3 route playback */

static bool
cs35l41_va_on(void)
{
	const struct cmd_db_header *db;
	struct darwin_vreg_request request = { 0 };
	const char *problem;

	if (darwin_board()->rpmh.cmd_db == 0 || darwin_board()->rpmh.cmd_db_size == 0) {
		darwin_say("cs35l41: VA: no RPMh command database is described\n");
		return false;
	}
	db = (const struct cmd_db_header *)ml_io_map_wcomb(darwin_board()->rpmh.cmd_db,
	    darwin_board()->rpmh.cmd_db_size);
	if (db == NULL || !darwin_cmd_db_valid(db)) {
		darwin_say("cs35l41: VA: the RPMh command database is unavailable\n");
		return false;
	}
	if (!darwin_vreg_find(&va_supply, db, darwin_board()->rpmh.cmd_db_size, "smpa4", CMD_DB_VRM)) {
		return false;
	}
	va_rsc = ml_io_map(darwin_board()->rpmh.rsc, RSC_SIZE);
	if (va_rsc == 0) {
		darwin_say("cs35l41: VA: the RPMh command sequencer could not be mapped\n");
		return false;
	}
	if (!darwin_vreg_on(&request, &va_supply, CS35L41_VA_MV, PMIC5_SMPS_MODE_AUTO, NULL)) {
		return false;
	}
	darwin_rpmh_lock();
	problem = darwin_vreg_send(va_rsc, darwin_board()->rpmh.tcs_offset, &request);
	darwin_rpmh_unlock();
	if (problem != NULL) {
		darwin_say("cs35l41: VA: smpa4 request: %s\n", problem);
	}
	if (!va_supply.voted) {
		return false;
	}
	sleep_ms(10);
	darwin_say("cs35l41: VA smpa4 enabled at %u mV in AUTO mode\n", CS35L41_VA_MV);
	return true;
}

static void
cs35l41_va_off(void)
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
		darwin_say("cs35l41: VA smpa4 disable: %s\n", problem);
	} else {
		darwin_say("cs35l41: VA smpa4 vote withdrawn\n");
	}
}

static void
save_pin(unsigned pin)
{
	if (saved_count >= sizeof(saved) / sizeof(saved[0])) {
		return;
	}
	saved[saved_count].pin = pin;
	saved[saved_count].cfg = rd(GPIO_CFG(pin));
	saved[saved_count].io = rd(GPIO_IO(pin));
	saved_count++;
}

static void
restore_pins(void)
{
	while (saved_count != 0) {
		struct saved_pin *pin = &saved[--saved_count];

		wr(GPIO_IO(pin->pin), pin->io & 2);
		wr(GPIO_CFG(pin->pin), pin->cfg);
	}
}

static bool
amplifier_clocks_on(void)
{
	uint32_t votes = VOTE_M_AHB | VOTE_S_AHB | VOTE_SE;
	uint32_t best = UINT32_MAX;

	gcc_cc.base = gcc;
	if (!darwin_cc_votes_on(&gcc_journal, &gcc_cc, WIRED->vote_register, votes, "cs35l41 qup1")) {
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

		if (!darwin_cc_rcg_set(&gcc_journal, &gcc_cc, GCC_SE_CMD, &xo, 8, "cs35l41 se")) {
			return false;
		}
		se_source_hz = XO_HZ;
		se_clock_select = 0;
	}
	if (se_source_hz == 0 || !darwin_cc_cbcr_ready(rd(GCC_M_AHB)) ||
	    !darwin_cc_cbcr_ready(rd(GCC_S_AHB)) || (rd(GCC_SE_CBCR) & CC_CBCR_OFF)) {
		darwin_say("cs35l41: QUP1 SE0 clocks did not come on (votes %#x, clocks %#x %#x %#x, rate %#x)\n",
		    rd(GCC_VOTE), rd(GCC_M_AHB), rd(GCC_S_AHB), rd(GCC_SE_CBCR),
		    rd(gcc + GCC_SE_CFG));
		return false;
	}
	darwin_say("cs35l41: QUP1 SE0 clocks are on: votes %#x, M/S/SE %#x %#x %#x, source %u Hz\n",
	    rd(GCC_VOTE), rd(GCC_M_AHB), rd(GCC_S_AHB), rd(GCC_SE_CBCR), se_source_hz);
	clocks_started = true;
	return true;
}

static void
cs35l41_look(void)
{
	darwin_say("cs35l41: as found (cs35l41=-1: looking only): votes %#x, M/S/SE clocks %#x %#x %#x, "
	    "rate cfg %#x dfs %#x\n", rd(GCC_VOTE), rd(GCC_M_AHB), rd(GCC_S_AHB),
	    rd(GCC_SE_CBCR), rd(gcc + GCC_SE_CFG), rd(gcc + GCC_SE_DFSR));
	darwin_say("cs35l41: pins %u/%u/%u/%u cfg %#x %#x %#x %#x; cs1 gpio%u cfg %#x; reset gpio%u cfg %#x/%u; "
	    "irq gpio%u cfg %#x/%u and gpio%u cfg %#x/%u\n",
	    WIRED->pins[0], WIRED->pins[1], WIRED->pins[2], WIRED->pins[3],
	    rd(GPIO_CFG(WIRED->pins[0])), rd(GPIO_CFG(WIRED->pins[1])), rd(GPIO_CFG(WIRED->pins[2])),
	    rd(GPIO_CFG(WIRED->pins[3])), WIRED->cs1_pin, rd(GPIO_CFG(WIRED->cs1_pin)),
	    WIRED->reset, rd(GPIO_CFG(WIRED->reset)), rd(GPIO_IO(WIRED->reset)) & 1,
	    WIRED->interrupt[0], rd(GPIO_CFG(WIRED->interrupt[0])), rd(GPIO_IO(WIRED->interrupt[0])) & 1,
	    WIRED->interrupt[1], rd(GPIO_CFG(WIRED->interrupt[1])), rd(GPIO_IO(WIRED->interrupt[1])) & 1);
	darwin_say("cs35l41: cs35l41=-1: no clock, pin, reset or amplifier register was written\n");
}

static void
cs35l41_pins_save(void)
{
	for (unsigned i = 0; i < 4; i++) {
		save_pin(WIRED->pins[i]);
	}
	save_pin(WIRED->cs1_pin);
	save_pin(WIRED->reset);
}

static void
cs35l41_pins_on(void)
{
	for (unsigned i = 0; i < 4; i++) {
		gpio_configure(WIRED->pins[i], WIRED->pin_function, PULL_NONE, 6, false);
	}
	gpio_configure(WIRED->cs1_pin, WIRED->cs1_function, PULL_NONE, 6, false);

	/* The reset line is active low. The data sheet's minimum pulse is 2 ms; keep it low for 3 ms. */
	gpio_output(WIRED->reset, false, PULL_NONE, 2);
	sleep_ms(3);
	gpio_output(WIRED->reset, true, PULL_NONE, 2);
	sleep_ms(3);
}

/*
 * The M1971 pinctrl group is ordered MISO, MOSI, SCLK, CS0; the second amplifier uses GPIO95 as CS1.
 * This fallback uses mode 0 at roughly 330 kHz, slow enough for the CS35L41's 12 MHz maximum.
 */
static void
cs35l41_bitbang_pins_on(void)
{
	gpio_output(WIRED->pins[3], true, PULL_NONE, 2);
	gpio_output(WIRED->cs1_pin, true, PULL_NONE, 2);
	gpio_output(WIRED->pins[2], false, PULL_NONE, 2);
	gpio_output(WIRED->pins[1], false, PULL_NONE, 2);
	gpio_configure(WIRED->pins[0], 0, PULL_NONE, 2, false);

	gpio_output(WIRED->reset, false, PULL_NONE, 2);
	sleep_ms(3);
	gpio_output(WIRED->reset, true, PULL_NONE, 2);
	sleep_ms(3);
}

static bool
cs35l41_bitbang_transfer(uint32_t chip_select, const uint8_t *tx, uint8_t *rx, uint32_t length)
{
	unsigned chip_select_pin;

	if (chip_select >= WIRED->count || chip_select > 1) {
		return false;
	}
	chip_select_pin = chip_select == 0 ? WIRED->pins[3] : WIRED->cs1_pin;
	gpio_set(chip_select_pin, false);
	sleep_us(2);
	for (uint32_t i = 0; i < length; i++) {
		uint8_t incoming = 0;

		for (int bit = 7; bit >= 0; bit--) {
			gpio_set(WIRED->pins[1], (tx[i] >> bit) & 1);
			sleep_us(1);
			gpio_set(WIRED->pins[2], true);
			sleep_us(1);
			incoming = (uint8_t)((incoming << 1) | gpio_get(WIRED->pins[0]));
			gpio_set(WIRED->pins[2], false);
			sleep_us(1);
		}
		rx[i] = incoming;
	}
	gpio_set(chip_select_pin, true);
	sleep_us(5);
	return true;
}

static bool
cs35l41_read(uint32_t chip_select, uint32_t reg, uint32_t *value)
{
	static unsigned logged;
	uint8_t tx[10] = { 0 }, rx[10] = { 0 };
	uint32_t address = reg | CS35L41_READ;

	tx[0] = (uint8_t)(address >> 24);
	tx[1] = (uint8_t)(address >> 16);
	tx[2] = (uint8_t)(address >> 8);
	tx[3] = (uint8_t)address;
	if (bitbang_mode) {
		if (!cs35l41_bitbang_transfer(chip_select, tx, rx, sizeof(tx))) {
			return false;
		}
	} else if (!geni_spi_select(chip_select) || !geni_transfer(tx, rx, sizeof(tx))) {
		return false;
	}
	if (logged < 4) {
		darwin_say("cs35l41: raw read CS%u register %#x: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
		    chip_select, reg, rx[0], rx[1], rx[2], rx[3], rx[4], rx[5], rx[6], rx[7], rx[8], rx[9]);
		logged++;
	}
	*value = (uint32_t)rx[6] << 24 | (uint32_t)rx[7] << 16 | (uint32_t)rx[8] << 8 | rx[9];
	return true;
}

static bool
cs35l41_identify(uint32_t chip_select, uint32_t *id_out, uint32_t *revision_out)
{
	unsigned ready_attempts = bitbang_mode ? 100 : 5;
	uint32_t boot_status = 0, error_status = 0;

	for (unsigned attempt = 0; attempt < ready_attempts; attempt++) {
		if (cs35l41_read(chip_select, CS35L41_BOOT_STATUS, &boot_status) &&
		    (boot_status & CS35L41_BOOT_READY)) {
			break;
		}
		sleep_ms(1);
	}
	if (!(boot_status & CS35L41_BOOT_READY)) {
		darwin_say("cs35l41: amplifier %u (SPI CS%u) did not report boot ready (status %#x)\n",
		    chip_select, chip_select, boot_status);
		return false;
	}
	if (cs35l41_read(chip_select, CS35L41_ERROR_STATUS, &error_status) && (error_status & 0x80000000u)) {
		darwin_say("cs35l41: amplifier %u (SPI CS%u) boot error status %#x\n",
		    chip_select, chip_select, error_status);
	}

	for (unsigned attempt = 0; attempt < 5; attempt++) {
		uint32_t id = 0, revision = 0;

		if (cs35l41_read(chip_select, CS35L41_DEVID, &id) &&
		    cs35l41_read(chip_select, CS35L41_REVID, &revision)) {
			uint32_t expected = (revision & 0xf) & 1 ? CS35L41R_ID : CS35L41_ID;

			if (id == CS35L41_ID || id == CS35L41R_ID) {
				*id_out = id;
				*revision_out = revision;
				darwin_say("cs35l41: amplifier %u (SPI CS%u): DEVID %#x, REVID %#x, expected %#x: %s\n",
				    chip_select, chip_select, id, revision, expected,
				    id == expected ? "match" : "variant differs from revision parity");
				return true;
			}
		}
		sleep_ms(10);
	}
	darwin_say("cs35l41: amplifier %u (SPI CS%u) did not answer with a CS35L41 device ID\n",
	    chip_select, chip_select);
	return false;
}

static uint32_t
cs35l41_mask(unsigned shift, unsigned size)
{
	if (size == 0 || size > 32) {
		return size >= 32 ? 0xffffffffu : 0;
	}
	if (size == 32) {
		return 0xffffffffu;
	}
	return ((1u << size) - 1u) << shift;
}

static bool
cs35l41_write(uint32_t chip_select, uint32_t reg, uint32_t value)
{
	uint8_t tx[10] = { 0 }, rx[10] = { 0 };

	tx[0] = (uint8_t)(reg >> 24);
	tx[1] = (uint8_t)(reg >> 16);
	tx[2] = (uint8_t)(reg >> 8);
	tx[3] = (uint8_t)reg;
	tx[6] = (uint8_t)(value >> 24);
	tx[7] = (uint8_t)(value >> 16);
	tx[8] = (uint8_t)(value >> 8);
	tx[9] = (uint8_t)value;
	if (bitbang_mode) {
		if (!cs35l41_bitbang_transfer(chip_select, tx, rx, sizeof(tx))) {
			darwin_say("cs35l41: amplifier %u: write of %#x to %#x failed on the GPIO bus\n",
			    chip_select, value, reg);
			return false;
		}
	} else if (!geni_spi_select(chip_select) || !geni_transfer(tx, rx, sizeof(tx))) {
		darwin_say("cs35l41: amplifier %u: write of %#x to %#x failed on the GENI bus\n",
		    chip_select, value, reg);
		return false;
	}
	return true;
}

static bool
cs35l41_write_check(uint32_t chip_select, uint32_t reg, uint32_t value, uint32_t mask)
{
	uint32_t got = 0;

	if (!cs35l41_write(chip_select, reg, value) || !cs35l41_read(chip_select, reg, &got)) {
		return false;
	}
	if ((got & mask) != (value & mask)) {
		darwin_say("cs35l41: amplifier %u register %#x: wrote %#x, reads %#x (mask %#x)\n",
		    chip_select, reg, value & mask, got & mask, mask);
		return false;
	}
	return true;
}

static bool
cs35l41_update_bits(uint32_t chip_select, uint32_t reg, uint32_t mask, uint32_t value, bool verify)
{
	uint32_t old = 0, wanted, now = 0;

	if (!cs35l41_read(chip_select, reg, &old)) {
		return false;
	}
	wanted = (old & ~mask) | (value & mask);
	if (wanted == old) {
		return true;
	}
	if (!cs35l41_write(chip_select, reg, wanted)) {
		return false;
	}
	if (!verify) {
		return true;
	}
	if (!cs35l41_read(chip_select, reg, &now)) {
		return false;
	}
	if ((now & mask) != (value & mask)) {
		darwin_say("cs35l41: amplifier %u register %#x update: wrote %#x, reads %#x (mask %#x)\n",
		    chip_select, reg, value & mask, now & mask, mask);
		return false;
	}
	return true;
}

static void
cs35l41_show_regs(uint32_t chip)
{
	uint32_t otpid = 0, pwr1 = 0, pwr2 = 0, pwr3 = 0, fmt = 0, slots = 0, wl = 0, en = 0;
	uint32_t dac = 0, vol = 0, gain = 0, gpio2 = 0, pad = 0, mask1 = 0, st1 = 0, st4 = 0;
	uint32_t bst_cur = 0, bst_coeff = 0, bst_slope = 0, bst_dcm = 0;

	(void)cs35l41_read(chip, CS35L41_OTPID, &otpid);
	(void)cs35l41_read(chip, CS35L41_PWR_CTRL1, &pwr1);
	(void)cs35l41_read(chip, CS35L41_PWR_CTRL2, &pwr2);
	(void)cs35l41_read(chip, CS35L41_PWR_CTRL3, &pwr3);
	(void)cs35l41_read(chip, CS35L41_SP_FORMAT, &fmt);
	(void)cs35l41_read(chip, CS35L41_SP_FRAME_RX_SLOT, &slots);
	(void)cs35l41_read(chip, CS35L41_SP_RX_WL, &wl);
	(void)cs35l41_read(chip, CS35L41_SP_ENABLES, &en);
	(void)cs35l41_read(chip, CS35L41_DAC_PCM1_SRC, &dac);
	(void)cs35l41_read(chip, CS35L41_AMP_DIG_VOL_CTRL, &vol);
	(void)cs35l41_read(chip, CS35L41_AMP_GAIN_CTRL, &gain);
	(void)cs35l41_read(chip, CS35L41_GPIO2_CTRL1, &gpio2);
	(void)cs35l41_read(chip, CS35L41_GPIO_PAD_CONTROL, &pad);
	(void)cs35l41_read(chip, CS35L41_IRQ1_MASK1, &mask1);
	(void)cs35l41_read(chip, CS35L41_IRQ1_STATUS1, &st1);
	(void)cs35l41_read(chip, CS35L41_IRQ1_STATUS4, &st4);
	(void)cs35l41_read(chip, CS35L41_BSTCVRT_PEAK_CUR, &bst_cur);
	(void)cs35l41_read(chip, CS35L41_BSTCVRT_COEFF, &bst_coeff);
	(void)cs35l41_read(chip, CS35L41_BSTCVRT_SLOPE_LBST, &bst_slope);
	(void)cs35l41_read(chip, CS35L41_BSTCVRT_DCM_CTRL, &bst_dcm);
	darwin_say("cs35l41: amplifier %u registers: OTPID %#x, PWR %#x/%#x/%#x, SP %#x slots %#x wl %#x en %#x"
	    ", DAC %#x, VOL %#x, GAIN %#x\n", chip, otpid, pwr1, pwr2, pwr3, fmt, slots, wl, en, dac, vol, gain);
	darwin_say("cs35l41: amplifier %u registers: GPIO2 %#x pad %#x, IRQ mask %#x status %#x/%#x, "
	    "BST cur %#x coeff %#x slope %#x dcm %#x\n",
	    chip, gpio2, pad, mask1, st1, st4, bst_cur, bst_coeff, bst_slope, bst_dcm);
}

static bool
cs35l41_apply_errata(uint32_t chip, uint32_t revision)
{
	const struct cs35l41_reg_pair *seq;
	size_t count;

	if (revision == 0xa0u) {
		seq = reva0_errata;
		count = sizeof(reva0_errata) / sizeof(reva0_errata[0]);
	} else if (revision == 0xb0u) {
		seq = revb0_errata;
		count = sizeof(revb0_errata) / sizeof(revb0_errata[0]);
	} else {
		darwin_say("cs35l41: amplifier %u: unsupported revision %#x, no errata sequence\n", chip, revision);
		return false;
	}
	for (size_t i = 0; i < count; i++) {
		if (!cs35l41_write(chip, seq[i].reg, seq[i].value)) {
			return false;
		}
	}
	uint32_t dcm = 0;
	if (!cs35l41_read(chip, CS35L41_BSTCVRT_DCM_CTRL, &dcm) || (dcm & 0xffu) != 0x51u) {
		darwin_say("cs35l41: amplifier %u: errata did not stick (DCM %#x)\n", chip, dcm);
		return false;
	}
	darwin_say("cs35l41: amplifier %u: %s errata applied (%zu writes), DCM %#x\n",
	    chip, revision == 0xa0u ? "REVA0" : "REVB0", count, dcm);
	return true;
}

static bool
cs35l41_otp_unpack(uint32_t chip)
{
	uint32_t otp[CS35L41_OTP_SIZE_WORDS];
	uint32_t otpid = 0;
	const struct cs35l41_otp_element *map;
	const char *map_name;
	int bit_offset = 16, word_offset = 2;
	unsigned applied = 0;

	if (!cs35l41_write(chip, CS35L41_TEST_KEY_CTL, 0x55u) ||
	    !cs35l41_write(chip, CS35L41_TEST_KEY_CTL, 0xaau)) {
		return false;
	}
	if (!cs35l41_read(chip, CS35L41_OTPID, &otpid)) {
		return false;
	}
	if (otpid == 0x01u || otpid == 0x08u) {
		map = cs35l41_otp_map_1;
		map_name = "map1";
	} else if (otpid == 0x02u || otpid == 0x03u || otpid == 0x06u) {
		map = cs35l41_otp_map_2;
		map_name = "map2";
	} else {
		darwin_say("cs35l41: amplifier %u: OTP map ID %#x is not one this driver knows\n", chip, otpid);
		(void)cs35l41_write(chip, CS35L41_TEST_KEY_CTL, 0xccu);
		(void)cs35l41_write(chip, CS35L41_TEST_KEY_CTL, 0x33u);
		return false;
	}
	for (unsigned i = 0; i < CS35L41_OTP_SIZE_WORDS; i++) {
		if (!cs35l41_read(chip, CS35L41_OTP_MEM0 + 4u * i, &otp[i])) {
			darwin_say("cs35l41: amplifier %u: OTP word %u could not be read\n", chip, i);
			(void)cs35l41_write(chip, CS35L41_TEST_KEY_CTL, 0xccu);
			(void)cs35l41_write(chip, CS35L41_TEST_KEY_CTL, 0x33u);
			return false;
		}
	}
	for (unsigned i = 0; i < CS35L41_NUM_OTP_ELEM; i++) {
		unsigned size = map[i].size, shift = map[i].shift;
		uint32_t reg = map[i].reg, value = 0;

		if (size == 0) {
			continue;
		}
		if (bit_offset + (int)size - 1 >= 32) {
			unsigned high = 32u - (unsigned)bit_offset;
			unsigned low_bits = size - high;
			uint32_t low_mask = low_bits >= 32 ? 0xffffffffu : ((1u << low_bits) - 1u);

			value = (otp[word_offset] >> bit_offset) |
			    ((otp[++word_offset] & low_mask) << high);
			bit_offset += (int)size - 32;
		} else {
			uint32_t mask = cs35l41_mask(0, size);

			value = (otp[word_offset] >> bit_offset) & mask;
			bit_offset += (int)size;
		}
		if (bit_offset == 32) {
			bit_offset = 0;
			word_offset++;
		}
		if (reg != 0 && size != 0) {
			uint32_t mask = cs35l41_mask(shift, size);

			if (!cs35l41_update_bits(chip, reg, mask, (value << shift) & mask, false)) {
				darwin_say("cs35l41: amplifier %u: OTP trim %u (reg %#x) could not be applied\n",
				    chip, i, reg);
				(void)cs35l41_write(chip, CS35L41_TEST_KEY_CTL, 0xccu);
				(void)cs35l41_write(chip, CS35L41_TEST_KEY_CTL, 0x33u);
				return false;
			}
			applied++;
		}
	}
	if (!cs35l41_write(chip, CS35L41_TEST_KEY_CTL, 0xccu) ||
	    !cs35l41_write(chip, CS35L41_TEST_KEY_CTL, 0x33u)) {
		return false;
	}
	amplifiers[chip].otp_id = otpid;
	darwin_say("cs35l41: amplifier %u: OTP ID %#x (%s), 32 words read, %u calibrations applied\n",
	    chip, otpid, map_name, applied);
	return true;
}

static bool
cs35l41_boost_config(uint32_t chip)
{
	const unsigned lbst = 0;        /* 1.0 uH: 1000 nH */
	const unsigned cap_range = 0;   /* 0..19 uF: 15 uF */
	const unsigned bst_ipk = 3500;  /* mA */
	unsigned ipk_scaled = ((bst_ipk - 1600u) / 50u) + 0x10u;

	if (!cs35l41_update_bits(chip, CS35L41_BSTCVRT_COEFF, 0x0000ffffu,
	    cs35l41_bst_k1[lbst][cap_range] | (uint32_t)cs35l41_bst_k2[lbst][cap_range] << 8, true) ||
	    !cs35l41_update_bits(chip, CS35L41_BSTCVRT_SLOPE_LBST, 0x0000ff03u,
	    (uint32_t)cs35l41_bst_slope[lbst] << 8 | lbst, true) ||
	    !cs35l41_update_bits(chip, CS35L41_BSTCVRT_PEAK_CUR, 0x7fu, ipk_scaled, true) ||
	    !cs35l41_update_bits(chip, CS35L41_PWR_CTRL2, CS35L41_BST_EN_MASK, CS35L41_BST_EN_DEFAULT, true)) {
		return false;
	}
	darwin_say("cs35l41: amplifier %u: boost 1000 nH / 15 uF / %u mA: K1 %#x K2 %#x slope %#x IPK %#x\n",
	    chip, bst_ipk, cs35l41_bst_k1[lbst][cap_range], cs35l41_bst_k2[lbst][cap_range],
	    cs35l41_bst_slope[lbst], ipk_scaled);
	return true;
}

static bool
cs35l41_prepare_chip(uint32_t chip)
{
	uint32_t status1 = 0, status4 = 0;

	if (!amplifiers[chip].present) {
		return false;
	}
	if (!cs35l41_update_bits(chip, CS35L41_GPIO2_CTRL1, CS35L41_GPIO_DIR | CS35L41_GPIO_POL, 0, true) ||
	    !cs35l41_update_bits(chip, CS35L41_GPIO_PAD_CONTROL, CS35L41_GPIO2_CTRL_MASK,
	    CS35L41_GPIO2_CTRL_INTR, true) ||
	    !cs35l41_write_check(chip, CS35L41_IRQ1_MASK1, CS35L41_IRQ_MASK_DEFAULT, 0xffffffffu) ||
	    !cs35l41_apply_errata(chip, amplifiers[chip].revision) ||
	    !cs35l41_otp_unpack(chip) ||
	    !cs35l41_write_check(chip, CS35L41_DSP1_RX1_SRC, chip == 0 ? 0x08u : 0x09u, 0xffffffffu) ||
	    !cs35l41_write_check(chip, CS35L41_DSP1_RX2_SRC, chip == 0 ? 0x08u : 0x09u, 0xffffffffu) ||
	    !cs35l41_boost_config(chip) ||
	    !cs35l41_write_check(chip, CS35L41_DAC_PCM1_SRC, CS35L41_DAC_SRC_ASP, 0x7fu) ||
	    !cs35l41_update_bits(chip, CS35L41_SP_ENABLES, CS35L41_SP_ENABLE_RX, 0, true) ||
	    !cs35l41_update_bits(chip, CS35L41_PWR_CTRL2, CS35L41_AMP_EN, 0, true) ||
	    !cs35l41_update_bits(chip, CS35L41_PWR_CTRL1, CS35L41_GLOBAL_EN, 0, true) ||
	    !cs35l41_update_bits(chip, CS35L41_AMP_DIG_VOL_CTRL, CS35L41_AMP_VOL_MASK,
	    CS35L41_AMP_VOL_FIELD(CS35L41_AMP_VOL_MUTE), true)) {
		return false;
	}
	(void)cs35l41_read(chip, CS35L41_IRQ1_STATUS1, &status1);
	(void)cs35l41_read(chip, CS35L41_IRQ1_STATUS4, &status4);
	amplifiers[chip].status1 = status1;
	amplifiers[chip].prepared = true;
	darwin_say("cs35l41: amplifier %u prepared: revision %#x, OTP %#x, status %#x/%#x, GLOBAL_EN off, muted\n",
	    chip, amplifiers[chip].revision, amplifiers[chip].otp_id, status1, status4);
	return true;
}

static void cs35l41_power_off(void);

static bool
cs35l41_bus_up(void)
{
	if (amplifier_bus_up) {
		return true;
	}
	if (darwin_board()->pins.tlmm == 0 || darwin_board()->clocks.gcc == 0) {
		darwin_say("cs35l41: disabled: the SoC file has no pins { } or clocks { }\n");
		return false;
	}
	if (tlmm == 0) {
		tlmm = ml_io_map(darwin_board()->pins.tlmm + WIRED->tlmm_offset, TLMM_SIZE);
	}
	if (gcc == 0) {
		gcc = ml_io_map(darwin_board()->clocks.gcc, GCC_SIZE);
	}
	if (tlmm == 0 || gcc == 0) {
		darwin_say("cs35l41: the pin controller or clock controller could not be mapped\n");
		return false;
	}
	if (!cs35l41_va_on()) {
		return false;
	}
	cs35l41_pins_save();
	darwin_say("cs35l41: serial engine %#x, CS0/CS1 pins %u and %u, reset gpio%u\n",
	    WIRED->serial_engine, WIRED->pins[3], WIRED->cs1_pin, WIRED->reset);
	if (!amplifier_clocks_on()) {
		cs35l41_power_off();
		return false;
	}
	se = ml_io_map(WIRED->serial_engine, SE_SIZE);
	if (se == 0) {
		darwin_say("cs35l41: the serial engine could not be mapped\n");
		cs35l41_power_off();
		return false;
	}
	const char *problem = geni_spi_init(SPI_HZ);
	if (problem != NULL) {
		darwin_say("cs35l41: GENI SPI is unavailable: %s (firmware %#x, interface %#x); using GPIO SPI mode 0\n",
		    problem, rd(GENI_FW_REVISION_RO), rd(GENI_IF_DISABLE_RO));
		bitbang_mode = true;
		cs35l41_bitbang_pins_on();
	} else {
		uint32_t divider = (rd(GENI_SER_M_CLK_CFG) >> 4) & 0xfff;

		darwin_say("cs35l41: GENI SPI firmware %#x, source %u Hz, select %u, divider %u, actual %u Hz\n",
		    rd(GENI_FW_REVISION_RO), se_source_hz, se_clock_select, divider,
		    divider ? se_source_hz / divider : 0);
		cs35l41_pins_on();
	}
	amplifier_bus_up = true;
	return true;
}

static bool
cs35l41_identify_all(void)
{
	unsigned matched = 0;

	for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
		uint32_t id, revision;

		amplifiers[chip].present = false;
		if (cs35l41_identify(chip, &id, &revision)) {
			amplifiers[chip].present = true;
			amplifiers[chip].id = id;
			amplifiers[chip].revision = revision;
			matched++;
		}
	}
	if (matched == WIRED->count) {
		return true;
	}
	if (!bitbang_mode) {
		bitbang_mode = true;
		darwin_say("cs35l41: GENI SPI did not identify both amplifiers; retrying through GPIO SPI mode 0\n");
		cs35l41_bitbang_pins_on();
		matched = 0;
		for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
			uint32_t id, revision;

			amplifiers[chip].present = false;
			if (cs35l41_identify(chip, &id, &revision)) {
				amplifiers[chip].present = true;
				amplifiers[chip].id = id;
				amplifiers[chip].revision = revision;
				matched++;
			}
		}
	}
	return matched == WIRED->count;
}

static bool
cs35l41_set_volume_chip(uint32_t chip, uint32_t below)
{
	if (below > CS35L41_AMP_VOL_MUTE) {
		below = CS35L41_AMP_VOL_MUTE;
	}
	return cs35l41_update_bits(chip, CS35L41_AMP_DIG_VOL_CTRL, CS35L41_AMP_VOL_MASK,
	    CS35L41_AMP_VOL_FIELD(below), true);
}

static bool
cs35l41_apply_patch(uint32_t chip, const struct cs35l41_reg_pair *seq, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		if (!cs35l41_write(chip, seq[i].reg, seq[i].value)) {
			return false;
		}
	}
	return true;
}

/*
 * CS35L41 DSP1 speaker protection (Halo v3 + CSPL), from the M1971 vendor audio_cs35l41.ko:
 *   - dsp->base = 0x02b80000, sysinfo = 0x025e0000, IRQ1 status base = 0x00010010
 *   - packed memory windows: PM_PACKED 0x03800000, XM_PACKED 0x02000000, YM_PACKED 0x02c00000
 *   - unpacked windows: XM 0x02800000 (cs_dsp region type 0x11 unpacked is 0x02400000), YM 0x03400000
 *   - the vendor's CSPL mailbox uses IRQ1_STATUS2 bit 21 (0x200000) and DSP_MBOX_2 (0x13004) for
 *     status, and DSP_VIRT1_MBOX_1 (0x13020) for the command.  Commands are PAUSE=1, RESUME=2,
 *     REINIT=3, STOP_PRE_REINIT=4; the firmware answers 1 (paused) to PAUSE and 0 (running) to RESUME.
 *   - in the vendor's mixer_paths_meizu.xml, the stereo speaker ("speaker") path sets:
 *       RCV (chip 0, audio-channel 8): DSP1 Firmware = Protection Left, DSP RX1/2 = ASPRX1/ASPRX2
 *       SPK (chip 1, audio-channel 9): DSP1 Firmware = Protection Right, DSP RX1/2 = ASPRX1/ASPRX2
 *       both: PCM Source = DSP (DAC_PCM1_SRC = 0x32)
 *     The "Original" blocks in that XML confirm chip 0 takes -left and chip 1 takes -right.
 */
#define CS35L41_DSP1_CTRL_BASE      0x02b80000u
#define CS35L41_DSP1_SYS_ID         0x025e0000u
#define CS35L41_DSP1_PM_PACKED      0x03800000u
#define CS35L41_DSP1_XM_PACKED      0x02000000u
#define CS35L41_DSP1_YM_PACKED      0x02c00000u
#define CS35L41_DSP1_XM_UNPACK24    0x02800000u
#define CS35L41_DSP1_YM_UNPACK32    0x03000000u  /* cs_dsp region type 0x6 base in audio_cs35l41.ko */
#define CS35L41_DSP1_XM_ADSP2       0x02400000u
#define CS35L41_DSP1_CORE_SOFT_RESET (CS35L41_DSP1_CTRL_BASE + 0x10u)
#define CS35L41_DSP1_RX1_RATE       (CS35L41_DSP1_CTRL_BASE + 0x80u)
#define CS35L41_DSP1_TX1_RATE       (CS35L41_DSP1_CTRL_BASE + 0x280u)
#define CS35L41_DSP1_SCRATCH1       (CS35L41_DSP1_CTRL_BASE + 0x5c0u)
#define CS35L41_DSP1_CCM_CORE_CTRL  0x02bc1000u
#define CS35L41_DSP1_INTPCTL_NMI_CTRL 0x02bc6008u
#define CS35L41_DSP_MBOX_1          0x00013000u
#define CS35L41_DSP_MBOX_2          0x00013004u
#define CS35L41_DSP_VIRT1_MBOX_1    0x00013020u
#define CS35L41_IRQ2_STATUS2        0x00010814u
#define CS35L41_IRQ2_MASK2          0x00010914u
#define CS35L41_DSP_MBOX_IRQ        0x00200000u
#define CS35L41_PLL_DSP_CLK_EN      0x00010000u

#define WMFW_HALO_CORE              4u
#define CS35L41_PROT_CMD_PAUSE      1u
#define CS35L41_PROT_CMD_RESUME     2u
#define CS35L41_PROT_CMD_REINIT     3u
#define CS35L41_PROT_CMD_OUT_ENABLE 7u

struct cs35l41_prot_alg {
	uint32_t id, version, xm_base, xm_size, ym_base, ym_size;
};

static uint32_t
cs35l41_le16(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t
cs35l41_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Packed DSP memory takes one raw 4-byte value per 10-byte SPI register transaction. */
static bool
cs35l41_write_raw(uint32_t chip, uint32_t reg, const uint8_t bytes[4])
{
	uint8_t tx[10] = { 0 }, rx[10] = { 0 };

	tx[0] = (uint8_t)(reg >> 24);
	tx[1] = (uint8_t)(reg >> 16);
	tx[2] = (uint8_t)(reg >> 8);
	tx[3] = (uint8_t)reg;
	tx[6] = bytes[0];
	tx[7] = bytes[1];
	tx[8] = bytes[2];
	tx[9] = bytes[3];
	if (bitbang_mode) {
		return cs35l41_bitbang_transfer(chip, tx, rx, sizeof(tx));
	}
	return geni_spi_select(chip) && geni_transfer(tx, rx, sizeof(tx));
}

static bool
cs35l41_write_block(uint32_t chip, uint32_t reg, const uint8_t *data, uint32_t length)
{
	if ((reg & 3u) != 0 || (length & 3u) != 0) {
		darwin_say("cs35l41: prot chip %u raw write rejected: reg %#x length %u\n", chip, reg, length);
		return false;
	}
	for (uint32_t sent = 0; sent < length; sent += 4) {
		bool written = false;

		for (unsigned attempt = 0; attempt < 3 && !written; attempt++) {
			written = cs35l41_write_raw(chip, reg + sent, data + sent);
		}
		if (!written) {
			darwin_say("cs35l41: prot chip %u raw write failed at %#x + %u\n", chip, reg, sent);
			return false;
		}
	}
	return true;
}

/*
 * Validate a Halo v3 WMFW before touching DSP memory.  Each packed XM/YM DSP word is three bytes in
 * the packed window, PM is five bytes, and region offsets in the header are in DSP words.  The
 * file's region header is 8 bytes (the same WMFW layout as board/cs48l32.c): a little-endian word
 * whose high byte (data[pos + 3]) is the region type and whose low 24 bits are the word offset,
 * followed by a little-endian byte length.
 */
static bool
cs35l41_prot_validate_wmfw(const uint8_t *data, uint64_t size, uint32_t *header_len,
    uint32_t *regions_out, uint64_t *bytes_out)
{
	uint32_t hlen, xm_words, ym_words, pm_words, pos, regions = 0;
	uint64_t written = 0;

	if (size < 40 || memcmp(data, "WMFW", 4) != 0) {
		darwin_say("cs35l41: prot firmware is not a complete WMFW image\n");
		return false;
	}
	hlen = cs35l41_le32(data + 4);
	if (hlen < 40 || hlen > size || hlen > 0x1000 || data[10] != WMFW_HALO_CORE || data[11] < 1) {
		darwin_say("cs35l41: prot WMFW header %u or core %u version %u unsupported\n",
		    hlen, data[10], data[11]);
		return false;
	}
	xm_words = cs35l41_le32(data + 12);
	ym_words = cs35l41_le32(data + 16);
	pm_words = cs35l41_le32(data + 20);
	if (xm_words == 0 || ym_words == 0 || pm_words == 0 ||
	    (uint64_t)xm_words * 3 > 0x1000000 || (uint64_t)ym_words * 3 > 0x1000000 ||
	    (uint64_t)pm_words * 5 > 0x1000000) {
		darwin_say("cs35l41: prot WMFW memory sizes XM %u YM %u PM %u invalid\n",
		    xm_words, ym_words, pm_words);
		return false;
	}
	pos = hlen;
	while (pos < size) {
		uint32_t type, offset, length;

		if (size - pos < 8) {
			darwin_say("cs35l41: prot WMFW ends inside a region header at %u\n", pos);
			return false;
		}
		type = data[pos + 3];
		offset = cs35l41_le32(data + pos) & 0xffffffu;
		length = cs35l41_le32(data + pos + 4);
		if (length > size - pos - 8) {
			darwin_say("cs35l41: prot WMFW region type %#x at %u overruns file\n", type, pos);
			return false;
		}
		switch (type) {
		case 0x10:
			if (length == 0 || (length & 3u) != 0 ||
			    (uint64_t)offset * 5 + length > (uint64_t)pm_words * 5) {
				darwin_say("cs35l41: prot PM_PACKED region at %#x out of bounds\n", offset);
				return false;
			}
			written += length;
			regions++;
			break;
		case 0x11:
			if (length == 0 || (length & 3u) != 0 ||
			    (uint64_t)offset * 3 + length > (uint64_t)xm_words * 3) {
				darwin_say("cs35l41: prot XM_PACKED region at %#x out of bounds\n", offset);
				return false;
			}
			written += length;
			regions++;
			break;
		case 0x12:
			if (length == 0 || (length & 3u) != 0 ||
			    (uint64_t)offset * 3 + length > (uint64_t)ym_words * 3) {
				darwin_say("cs35l41: prot YM_PACKED region at %#x out of bounds\n", offset);
				return false;
			}
			written += length;
			regions++;
			break;
		case 0xf0:
			if (length == 0 || (length & 3u) != 0 || offset < 0x10000u) {
				darwin_say("cs35l41: prot ABSOLUTE region at %#x has bad length %u\n",
				    offset, length);
				return false;
			}
			written += length;
			regions++;
			break;
		default:
			/* Metadata, algorithm descriptions (0xf2) and text regions do not program memory. */
			break;
		}
		pos += 8 + length;
	}
	if (pos != size) {
		darwin_say("cs35l41: prot WMFW region walk ended at %u of %llu\n",
		    pos, (unsigned long long)size);
		return false;
	}
	*header_len = hlen;
	*regions_out = regions;
	*bytes_out = written;
	return true;
}

static bool
cs35l41_prot_load_wmfw(uint32_t chip, const uint8_t *data, uint64_t size, uint32_t *regions_out,
    uint64_t *written_out)
{
	uint32_t hlen, pos;
	uint64_t written = 0;

	if (!cs35l41_prot_validate_wmfw(data, size, &hlen, regions_out, &written)) {
		return false;
	}
	pos = hlen;
	while (pos < size) {
		uint32_t type = data[pos + 3];
		uint32_t offset = cs35l41_le32(data + pos) & 0xffffffu;
		uint32_t length = cs35l41_le32(data + pos + 4);
		const uint8_t *payload = data + pos + 8;
		uint32_t address = 0;

		switch (type) {
		case 0x10:
			address = CS35L41_DSP1_PM_PACKED + offset * 5;
			break;
		case 0x11:
			address = (CS35L41_DSP1_XM_PACKED + offset * 3) & ~3u;
			break;
		case 0x12:
			address = (CS35L41_DSP1_YM_PACKED + offset * 3) & ~3u;
			break;
		case 0xf0:
			address = offset;
			break;
		default:
			pos += 8 + length;
			continue;
		}
		darwin_say("cs35l41: prot chip %u write WMFW type %#x at reg %#x (%u bytes)\n",
		    chip, type, address, length);
		if (!cs35l41_write_block(chip, address, payload, length)) {
			return false;
		}
		written += length;
		pos += 8 + length;
	}
	*written_out = written;
	return true;
}

static bool
cs35l41_prot_read_xm_words(uint32_t chip, uint32_t byte_offset, uint32_t *words, unsigned count)
{
	for (unsigned i = 0; i < count; i++) {
		if (!cs35l41_read(chip, CS35L41_DSP1_XM_UNPACK24 + byte_offset + 4 * i, &words[i])) {
			darwin_say("cs35l41: prot chip %u XM read failed at %#x\n",
			    chip, CS35L41_DSP1_XM_UNPACK24 + byte_offset + 4 * i);
			return false;
		}
	}
	return true;
}

/*
 * Load one packed .bin coefficient block (a 20-byte coeff_item with packed type 0x10..0x12) into the
 * target packed memory window.  The .bin payload bytes are raw SPI register values, one 32-bit
 * register per 4 bytes, and the destination advances 5 or 3 bytes per DSP word.
 */
static bool
cs35l41_prot_load_bin(uint32_t chip, const uint8_t *data, uint64_t size, const struct cs35l41_prot_alg *alg)
{
	uint32_t hlen, pos, written_blocks = 0;
	uint64_t written_bytes = 0;

	if (size < 16 || memcmp(data, "WMDR", 4) != 0 || cs35l41_le32(data + 4) < 16 ||
	    cs35l41_le32(data + 4) > size) {
		darwin_say("cs35l41: prot chip %u coefficient file is not a complete WMDR image\n", chip);
		return false;
	}
	if (data[11] != 1) {
		darwin_say("cs35l41: prot chip %u coefficient format %u unsupported\n", chip, data[11]);
		return false;
	}
	hlen = cs35l41_le32(data + 4);
	pos = hlen;
	while (pos < size) {
		uint16_t offset, type;
		uint32_t alg_id, version, length, address = 0;
		const uint8_t *payload;

		if (size - pos < 20) {
			darwin_say("cs35l41: prot chip %u WMDR ends inside a 20-byte item header at %u\n",
			    chip, pos);
			return false;
		}
		offset = (uint16_t)cs35l41_le16(data + pos);
		type = (uint16_t)cs35l41_le16(data + pos + 2);
		alg_id = cs35l41_le32(data + pos + 4);
		version = cs35l41_le32(data + pos + 8);
		length = cs35l41_le32(data + pos + 16);
		if ((uint64_t)pos + 20 + length > size) {
			darwin_say("cs35l41: prot chip %u WMDR item at %u overruns file\n", chip, pos);
			return false;
		}
		if (type == 0xfe00 || type == 0xff00) {
			/* File path or comment text: skip, advancing by aligned length. */
			pos = (pos + length + 23u) & ~3u;
			continue;
		}
		if (type == 0x12 && alg_id == alg->id) {
			if ((uint64_t)offset * 3 + length > (uint64_t)alg->ym_size * 3) {
				darwin_say("cs35l41: prot chip %u packed YM coeff offset %#x length %u exceeds "
				    "alg YM size %#x\n", chip, offset, length, alg->ym_size);
				return false;
			}
			address = (CS35L41_DSP1_YM_PACKED +
			    ((alg->ym_base + offset) * 3u & ~3u));
		} else if (type == 0x6 && alg_id == alg->id) {
			/* Unpacked YM coefficient block (offset is a DSP word index into the algorithm's YM). */
			if ((uint64_t)offset + length / 4 > (uint64_t)alg->ym_size) {
				darwin_say("cs35l41: prot chip %u YM coeff offset %#x length %u exceeds "
				    "alg YM size %#x\n", chip, offset, length, alg->ym_size);
				return false;
			}
			address = CS35L41_DSP1_YM_UNPACK32 + (alg->ym_base + offset) * 4u;
		} else {
			darwin_say("cs35l41: prot chip %u skipping unsupported WMDR item type %#x alg %#x\n",
			    chip, type, alg_id);
			pos = (pos + length + 23u) & ~3u;
			continue;
		}
		payload = data + pos + 20;
		darwin_say("cs35l41: prot chip %u write coeff type %#x alg %#x v%#x at reg %#x (%u bytes, "
		    "item offset %#x)\n", chip, type, alg_id, version, address, length, offset);
		if (!cs35l41_write_block(chip, address, payload, length)) {
			return false;
		}
		written_blocks++;
		written_bytes += length;
		pos = (pos + length + 23u) & ~3u;
	}
	if (pos != size || written_blocks == 0) {
		darwin_say("cs35l41: prot chip %u WMDR walk ended at %u of %llu (%u blocks)\n",
		    chip, pos, (unsigned long long)size, written_blocks);
		return false;
	}
	darwin_say("cs35l41: prot chip %u loaded %u coefficient blocks, %llu bytes\n",
	    chip, written_blocks, (unsigned long long)written_bytes);
	return true;
}

static bool
cs35l41_prot_read_algs(uint32_t chip, struct cs35l41_prot_alg *algs, uint32_t *count)
{
	uint32_t header[10], list_words[6];
	const unsigned max_algs = 8;

	if (!cs35l41_prot_read_xm_words(chip, 0, header, 10)) {
		return false;
	}
	darwin_say("cs35l41: prot chip %u unpacked header: %06x %06x %06x %06x %06x %06x %06x %06x %06x %06x\n",
	    chip, header[0], header[1], header[2], header[3], header[4],
	    header[5], header[6], header[7], header[8], header[9]);
	if (header[0] != 0x040000u || (header[1] >> 16) != 3u || header[9] < 1 || header[9] > max_algs) {
		darwin_say("cs35l41: prot chip %u unexpected DSP header core/version/algs\n", chip);
		return false;
	}
	/*
	 * In the M1971 Halo v3 image the algorithm list is at unpacked XM byte offset 0x28
	 * (wm_halo_boot_work reads it at base + 0x28): six 32-bit register words per 24-byte entry,
	 * terminated by 0xbedead.  Log each entry we walk past so a layout surprise is visible.
	 */
	uint32_t list_byte = 0x28u;

	for (unsigned n = 0; n < max_algs; n++) {
		if (!cs35l41_prot_read_xm_words(chip, list_byte, list_words, 6)) {
			return false;
		}
		if (list_words[0] == 0xbedeadu) {
			break;
		}
		darwin_say("cs35l41: prot chip %u XM list entry %u: id %#x ver %#x xm %#x/%#x ym %#x/%#x\n",
		    chip, n, list_words[0], list_words[1], list_words[2], list_words[3],
		    list_words[4], list_words[5]);
		if (list_words[0] == 0xcd) {
			algs->id = list_words[0];
			algs->version = list_words[1];
			algs->xm_base = list_words[2];
			algs->xm_size = list_words[3];
			algs->ym_base = list_words[4];
			algs->ym_size = list_words[5];
		}
		list_byte += 24;
	}
	if (algs->id != 0xcd || algs->ym_size == 0) {
		darwin_say("cs35l41: prot chip %u did not find CSPL algorithm 0xcd in the list\n", chip);
		return false;
	}
	*count = 1;
	darwin_say("cs35l41: prot chip %u CSPL alg: id %#x ver %#x xm %#x/%#x ym %#x/%#x\n",
	    chip, algs->id, algs->version, algs->xm_base, algs->xm_size, algs->ym_base, algs->ym_size);
	return true;
}

/*
 * Vendor CSPL mailbox handshake from audio_cs35l41.ko's cs35l41_set_csplmboxcmd():
 *   1. write IRQ1_STATUS1 (0x10010) = 0x100000, IRQ1_MASK1 (0x10110) = 0x200000
 *   2. unmask IRQ1_MASK2 bit 20 (0x10914 update_bits mask 0x100000, value 0) -- the bit sits at
 *      0x100000 in IRQ1_MASK2 (which is +0x800 from MASK1 = 0x10910, and +0x900 = 0x10920? Use the
 *      exact addresses from the disassembly below).
 */
static bool
cs35l41_prot_mbox(uint32_t chip, uint32_t cmd, uint32_t *status_out)
{
	uint32_t irq2 = 0, sts = 0;
	uint32_t expected = 0;

	/* Exact register addresses from cs35l41_set_csplmboxcmd (0x3044..0x3240) in audio_cs35l41.ko:
	 * w22 = 0x10014, w22+0x800 = 0x10814 (IRQ2_STATUS2), w22+0x900 = 0x10914 (IRQ2_MASK2),
	 * w21 = 0x13004 (DSP_MBOX_2), w21+0x1c = 0x13020 (DSP_VIRT1_MBOX_1). */
	if (!cs35l41_write(chip, CS35L41_IRQ2_STATUS2, 0x00100000u) ||
	    !cs35l41_write(chip, CS35L41_IRQ2_STATUS2, CS35L41_DSP_MBOX_IRQ) ||
	    !cs35l41_update_bits(chip, CS35L41_IRQ2_MASK2, 0x00100000u, 0, false) ||
	    !cs35l41_write(chip, CS35L41_DSP_VIRT1_MBOX_1, cmd)) {
		darwin_say("cs35l41: prot chip %u mbox cmd %u SPI write failed\n", chip, cmd);
		return false;
	}
	for (unsigned i = 0; i < 6; i++) {
		sleep_ms(1);
		if (!cs35l41_read(chip, CS35L41_IRQ2_STATUS2, &irq2)) {
			continue;
		}
		if (irq2 & CS35L41_DSP_MBOX_IRQ) {
			break;
		}
	}
	bool ack = (irq2 & CS35L41_DSP_MBOX_IRQ) != 0;

	(void)cs35l41_write(chip, CS35L41_IRQ2_STATUS2, CS35L41_DSP_MBOX_IRQ);
	(void)cs35l41_update_bits(chip, CS35L41_IRQ2_MASK2, 0x00100000u, 0x00100000u, false);
	(void)cs35l41_read(chip, CS35L41_DSP_MBOX_2, &sts);

	switch (cmd) {
	case CS35L41_PROT_CMD_PAUSE:
		expected = 1u;
		break;
	case CS35L41_PROT_CMD_RESUME:
	case CS35L41_PROT_CMD_REINIT:
	case CS35L41_PROT_CMD_OUT_ENABLE:
		expected = 0u;
		break;
	default:
		expected = sts;
		break;
	}
	darwin_say("cs35l41: prot chip %u CSPL mbox cmd %u: ack=%d (IRQ2_STATUS2=%#x), "
	    "DSP_MBOX_2 status=%#x (expected %#x)\n",
	    chip, cmd, ack ? 1 : 0, irq2, sts, expected);
	if (status_out) {
		*status_out = sts;
	}
	return ack && sts == expected;
}

static void
cs35l41_prot_dsp_status(uint32_t chip, const char *when)
{
	uint32_t sysid = 0, scratch[4] = { 0 }, ccm = 0, rst = 0, mbox1 = 0, mbox2 = 0;
	uint32_t vio_x = 0, vio_y = 0, vio_pm = 0, vio_st[3] = { 0 };

	(void)cs35l41_read(chip, CS35L41_DSP1_SYS_ID, &sysid);
	for (unsigned i = 0; i < 4; i++) {
		(void)cs35l41_read(chip, CS35L41_DSP1_SCRATCH1 + 8 * i, &scratch[i]);
	}
	(void)cs35l41_read(chip, CS35L41_DSP1_CCM_CORE_CTRL, &ccm);
	(void)cs35l41_read(chip, CS35L41_DSP1_CORE_SOFT_RESET, &rst);
	(void)cs35l41_read(chip, CS35L41_DSP_MBOX_1, &mbox1);
	(void)cs35l41_read(chip, CS35L41_DSP_MBOX_2, &mbox2);
	(void)cs35l41_read(chip, 0x02bc3100u, &vio_x);
	(void)cs35l41_read(chip, 0x02bc3108u, &vio_y);
	(void)cs35l41_read(chip, 0x02bc3110u, &vio_pm);
	(void)cs35l41_read(chip, 0x02bc3104u, &vio_st[0]);
	(void)cs35l41_read(chip, 0x02bc310cu, &vio_st[1]);
	(void)cs35l41_read(chip, 0x02bc3114u, &vio_st[2]);
	darwin_say("cs35l41: prot chip %u %s: SYS_ID %#x CCM %#x RST %#x scratch %#x/%#x/%#x/%#x "
	    "MBOX1/2 %#x/%#x MPU VIO xm %#x(%#x) ym %#x(%#x) pm %#x(%#x)\n",
	    chip, when, sysid, ccm, rst, scratch[0], scratch[1], scratch[2], scratch[3],
	    mbox1, mbox2, vio_x, vio_st[0], vio_y, vio_st[1], vio_pm, vio_st[2]);
}

/* Stop the Halo core and return codec power/clocking to the prepared state. */
static void
cs35l41_prot_stop_chip(uint32_t chip)
{
	uint32_t sts = 0;

	if (prot_running_mask & (1u << chip)) {
		(void)cs35l41_prot_mbox(chip, CS35L41_PROT_CMD_PAUSE, &sts);
	}
	(void)cs35l41_update_bits(chip, CS35L41_DSP1_CCM_CORE_CTRL, 1u, 0, false);
	(void)cs35l41_write(chip, CS35L41_DSP1_CORE_SOFT_RESET, 1);
	sleep_ms(1);
	(void)cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_DSP_CLK_EN, 0, false);
	prot_running_mask &= ~(1u << chip);
}

/*
 * Load and start CSPL speaker protection on one prepared amplifier.
 * Follows wm_halo_boot_work + wm_halo_early_event(PRE_PMU) + wm_halo_event(POST_PMU) from the
 * M1971 vendor .ko, with coefficients written before the core is released to run.
 */
static bool
cs35l41_prot_start_chip(uint32_t chip)
{
	static const char *const wmfw_names[CS35L41_CHIPS] = {
		"cs35l41-dsp1-spk-prot-left.wmfw",
		"cs35l41-dsp1-spk-prot-right.wmfw",
	};
	static const char *const bin_names[CS35L41_CHIPS] = {
		"cs35l41-dsp1-spk-prot-left.bin",
		"cs35l41-dsp1-spk-prot-right.bin",
	};
	const uint8_t *wmfw = NULL, *bin = NULL;
	uint64_t wmfw_size = 0, bin_size = 0, written = 0, ignored = 0;
	uint32_t hlen = 0, regions = 0, saved_pll = 0, saved_pwr1 = 0;
	struct cs35l41_prot_alg alg = { 0 };
	uint32_t alg_count = 0;
	bool loaded = false;

	if (chip >= CS35L41_CHIPS || !amplifiers[chip].prepared) {
		return false;
	}
	wmfw = darwin_adsp_fw_file(wmfw_names[chip], &wmfw_size);
	if (wmfw == NULL) {
		darwin_say("cs35l41: prot firmware %s not found in FirmwarePack\n", wmfw_names[chip]);
		return false;
	}
	bin = darwin_adsp_fw_file(bin_names[chip], &bin_size);
	if (bin == NULL) {
		darwin_say("cs35l41: prot coefficient %s not found in FirmwarePack\n", bin_names[chip]);
		darwin_adsp_fw_free(wmfw, wmfw_size);
		return false;
	}
	darwin_say("cs35l41: prot chip %u FirmwarePack files: %s (%llu B), %s (%llu B)\n",
	    chip, wmfw_names[chip], (unsigned long long)wmfw_size,
	    bin_names[chip], (unsigned long long)bin_size);
	if (!cs35l41_prot_validate_wmfw(wmfw, wmfw_size, &hlen, &regions, &written)) {
		darwin_say("cs35l41: prot chip %u WMFW validation failed\n", chip);
		goto out;
	}

	/* fs_errata from cs35l41_dsp_init: all 8 RX and 8 TX DSP rate dividers set to 1 (48 kHz). */
	for (uint32_t i = 0; i < 8; i++) {
		if (!cs35l41_write(chip, CS35L41_DSP1_RX1_RATE + 8 * i, 1) ||
		    !cs35l41_write(chip, CS35L41_DSP1_TX1_RATE + 8 * i, 1)) {
			darwin_say("cs35l41: prot chip %u fs_errata write failed\n", chip);
			goto out;
		}
	}
	/* Voltage/current/temperature monitor sources required by CSPL protection. */
	if (!cs35l41_write(chip, 0x00004c50u, 0x28) ||   /* DSP1_RX5_SRC = VPMON */
	    !cs35l41_write(chip, 0x00004c54u, 0x29) ||   /* DSP1_RX6_SRC = VBSTMON */
	    !cs35l41_write(chip, 0x00004c58u, 0x3a) ||   /* DSP1_RX7_SRC = TEMPMON */
	    !cs35l41_write(chip, 0x00004c5cu, 0x3b)) {   /* DSP1_RX8_SRC = RSVD */
		darwin_say("cs35l41: prot chip %u DSP monitor source write failed\n", chip);
		goto out;
	}

	/* wm_halo_boot_work temporarily enables GLOBAL_EN and the DSP clock in PLL_CLK_CTRL bit 16. */
	(void)cs35l41_read(chip, CS35L41_PWR_CTRL1, &saved_pwr1);
	(void)cs35l41_read(chip, CS35L41_PLL_CLK_CTRL, &saved_pll);
	if (!cs35l41_update_bits(chip, CS35L41_PWR_CTRL1, CS35L41_GLOBAL_EN, CS35L41_GLOBAL_EN, false) ||
	    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_DSP_CLK_EN,
	    CS35L41_PLL_DSP_CLK_EN, false)) {
		darwin_say("cs35l41: prot chip %u temporary DSP clock/power enable failed\n", chip);
		goto out;
	}
	/* wm_halo_early_event(PRE_PMU): soft-reset the core (CCM_CORE_CTRL clear bit 0 happens on failure/stop). */
	if (!cs35l41_write(chip, CS35L41_DSP1_CORE_SOFT_RESET, 1)) {
		darwin_say("cs35l41: prot chip %u core soft reset failed\n", chip);
		goto restore;
	}
	(void)cs35l41_update_bits(chip, CS35L41_DSP1_CCM_CORE_CTRL, 1u, 0, false);
	sleep_ms(5);

	(void)cs35l41_prot_dsp_status(chip, "before firmware load");
	if (!cs35l41_prot_load_wmfw(chip, wmfw, wmfw_size, &regions, &written)) {
		darwin_say("cs35l41: prot chip %u WMFW load failed\n", chip);
		goto restore;
	}
	if (!cs35l41_prot_read_algs(chip, &alg, &alg_count)) {
		darwin_say("cs35l41: prot chip %u algorithm discovery failed\n", chip);
		goto restore;
	}
	/* Apply global calibration values (CAL_R = 7, AMBIENT = 8 in type 6 = YM_UNPACK32 algorithm words). */
	{
		uint32_t cal_r = 0, ambient = 0x1c;

		if (!cs35l41_write(chip, CS35L41_DSP1_YM_UNPACK32 + (alg.ym_base + 7) * 4u, cal_r) ||
		    !cs35l41_write(chip, CS35L41_DSP1_YM_UNPACK32 + (alg.ym_base + 8) * 4u, ambient)) {
			darwin_say("cs35l41: prot chip %u calibration write failed\n", chip);
			goto restore;
		}
	}
	if (!cs35l41_prot_load_bin(chip, bin, bin_size, &alg)) {
		darwin_say("cs35l41: prot chip %u coefficient load failed\n", chip);
		goto restore;
	}
	darwin_say("cs35l41: prot chip %u firmware and coefficients loaded (%u regions, %llu bytes)\n",
	    chip, regions, (unsigned long long)written);
	loaded = true;
	(void)ignored;

restore:
	if (loaded) {
		/*
		 * wm_halo_boot_work restores PLL_CLK_CTRL and PWR_CTRL1 (keeping bit 16 of PLL on if it
		 * enabled it for boot, then restoring the saved register; the core clock then comes from
		 * CCM and GLOBAL_EN).  Keep PLL bit16 set while the core runs, restore GLOBAL_EN=0 for
		 * pure DSP load, and restore saved_pll afterwards so regular I2S setup proceeds cleanly.
		 */
		(void)cs35l41_write(chip, CS35L41_PLL_CLK_CTRL, saved_pll);
		(void)cs35l41_write(chip, CS35L41_PWR_CTRL1, saved_pwr1);
		if (prot_mode >= 2) {
			/* wm_halo_event(POST_PMU): clear stream arb, set RX rates, disable NMI, start core. */
			uint32_t nmi = 0, core = 0;

			(void)cs35l41_read(chip, CS35L41_DSP1_INTPCTL_NMI_CTRL, &nmi);
			if (!cs35l41_write(chip, CS35L41_DSP1_CCM_CORE_CTRL, 0) ||
			    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_DSP_CLK_EN,
			    CS35L41_PLL_DSP_CLK_EN, false)) {
				darwin_say("cs35l41: prot chip %u DSP clock enable before start failed\n", chip);
				loaded = false;
				goto out;
			}
			(void)cs35l41_write(chip, CS35L41_DSP1_INTPCTL_NMI_CTRL, 0);
			(void)cs35l41_write(chip, CS35L41_DSP1_CCM_CORE_CTRL, 1);
			prot_running_mask |= (1u << chip);
			sleep_ms(20);
			(void)cs35l41_read(chip, CS35L41_DSP1_CCM_CORE_CTRL, &core);
			darwin_say("cs35l41: prot chip %u core started: CCM_CORE_CTRL %#x, NMI %#x\n",
			    chip, core, nmi);
			cs35l41_prot_dsp_status(chip, "after core start");
		}
	}
out:
	if (!loaded) {
		(void)cs35l41_write(chip, CS35L41_PLL_CLK_CTRL, saved_pll);
		(void)cs35l41_write(chip, CS35L41_PWR_CTRL1, saved_pwr1);
	}
	darwin_adsp_fw_free(wmfw, wmfw_size);
	darwin_adsp_fw_free(bin, bin_size);
	return loaded;
}

/*
 * boot-arg cs35l41_prot: 1 loads firmware + coefficients into both DSPs without starting them;
 * 2 also starts both cores and checks CSPL mailbox PAUSE/RESUME, then stops cleanly (and falls back
 * to direct ASP for sound=3/4 if asked). 3 lets darwin_cs35l41_start() route playback through the
 * CSPL protection DSP path, falling back to direct ASP automatically if protection fails to start.
 */
static bool
cs35l41_prot_run_probe(uint32_t mode)
{
	bool all_ok = true;
	uint32_t chip;

	for (chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
		prot_mode = mode;
		if (!cs35l41_prot_start_chip(chip)) {
			darwin_say("cs35l41: prot probe FAILED on amplifier %u (mode %u)\n", chip, mode);
			all_ok = false;
			break;
		}
		darwin_say("cs35l41: prot amplifier %u firmware load stage succeeded (mode %u)\n", chip, mode);
	}
	if (!all_ok) {
		for (uint32_t i = 0; i < CS35L41_CHIPS; i++) {
			cs35l41_prot_stop_chip(i);
		}
		return false;
	}
	if (mode >= 2) {
		for (chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
			uint32_t sts = 0;

			if (!cs35l41_prot_mbox(chip, CS35L41_PROT_CMD_PAUSE, &sts) ||
			    !cs35l41_prot_mbox(chip, CS35L41_PROT_CMD_RESUME, &sts)) {
				darwin_say("cs35l41: prot mailbox handshake FAILED on amplifier %u\n", chip);
				all_ok = false;
			}
		}
	}
	for (uint32_t i = 0; i < CS35L41_CHIPS; i++) {
		cs35l41_prot_stop_chip(i);
		(void)cs35l41_write(i, CS35L41_PWR_CTRL1, 0);
		(void)cs35l41_update_bits(i, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_DSP_CLK_EN, 0, false);
		amplifiers[i].prepared = false;
	}
	darwin_say("cs35l41: cs35l41_prot=%u diagnostic finished: %s (DSPs and power cleaned up)\n",
	    mode, all_ok ? "PASS" : "FAILED");
	return all_ok;
}

static void
cs35l41_power_off(void)
{
	for (uint32_t chip = 0; chip < CS35L41_CHIPS; chip++) {
		if (prot_running_mask & (1u << chip)) {
			cs35l41_prot_stop_chip(chip);
		}
	}
	restore_pins();
	if (clocks_started) {
		(void)darwin_cc_undo(&gcc_journal);
		clocks_started = false;
	}
	cs35l41_va_off();
	bitbang_mode = false;
	amplifier_bus_up = false;
}

static void
cs35l41_quiesce_chips(void)
{
	for (uint32_t chip = 0; chip < CS35L41_CHIPS; chip++) {
		if (prot_running_mask & (1u << chip)) {
			cs35l41_prot_stop_chip(chip);
		}
	}
	for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
		if (!amplifiers[chip].started) {
			continue;
		}
		(void)cs35l41_write(chip, CS35L41_PWR_CTRL1, 0);
		(void)cs35l41_write(chip, CS35L41_PWR_CTRL2, 0);
		(void)cs35l41_write(chip, CS35L41_SP_ENABLES, 0);
		amplifiers[chip].started = false;
	}
	amplifiers_started = false;
}

bool
darwin_cs35l41_prepare(void)
{
	if (!darwin_board_has(DARWIN_HAS_SPEAKER_CS35L41)) {
		return false;
	}
	if (amplifiers_prepared) {
		return true;
	}
	if (amplifiers_broken) {
		return false;
	}
	for (uint32_t chip = 0; chip < CS35L41_CHIPS; chip++) {
		amplifiers[chip].present = false;
		amplifiers[chip].prepared = false;
		amplifiers[chip].started = false;
		amplifiers[chip].otp_id = 0;
		amplifiers[chip].status1 = 0;
	}
	if (!cs35l41_bus_up()) {
		return false;
	}
	if (!cs35l41_identify_all()) {
		darwin_say("cs35l41: prepare failed: not both amplifiers answered\n");
		goto fail;
	}
	for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
		if (!cs35l41_prepare_chip(chip)) {
			darwin_say("cs35l41: prepare failed on amplifier %u\n", chip);
			goto fail;
		}
	}
	amplifiers_prepared = true;
	darwin_say("cs35l41: BOTH AMPLIFIERS PREPARED: errata, OTP calibration, boost and ASP input; powered down and muted\n");
	return true;

fail:
	amplifiers_broken = true;
	cs35l41_quiesce_chips();
	cs35l41_power_off();
	return false;
}

void
darwin_cs35l41_stop(void)
{
	if (!amplifiers_started) {
		return;
	}
	for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
		if (!amplifiers[chip].started) {
			continue;
		}
		(void)cs35l41_set_volume_chip(chip, CS35L41_AMP_VOL_MUTE);
		(void)cs35l41_update_bits(chip, CS35L41_PWR_CTRL1, CS35L41_GLOBAL_EN, 0, false);
		sleep_ms(1);
		(void)cs35l41_update_bits(chip, CS35L41_PWR_CTRL2, CS35L41_AMP_EN, 0, false);
		(void)cs35l41_update_bits(chip, CS35L41_SP_ENABLES, CS35L41_SP_ENABLE_RX, 0, false);
		(void)cs35l41_write_check(chip, CS35L41_DAC_PCM1_SRC, CS35L41_DAC_SRC_ASP, 0x7fu);
		(void)cs35l41_apply_patch(chip, pdn_patch, sizeof(pdn_patch) / sizeof(pdn_patch[0]));
		amplifiers[chip].started = false;
	}
	for (uint32_t chip = 0; chip < CS35L41_CHIPS; chip++) {
		cs35l41_prot_stop_chip(chip);
		(void)cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_DSP_CLK_EN, 0, false);
	}
	amplifiers_started = false;
	if (prot_running_mask != 0 || prot_mode == 3) {
		uint32_t ccm[CS35L41_CHIPS] = { 0 }, pwr1[CS35L41_CHIPS] = { 0 }, pll[CS35L41_CHIPS] = { 0 };

		for (uint32_t chip = 0; chip < CS35L41_CHIPS; chip++) {
			(void)cs35l41_read(chip, CS35L41_DSP1_CCM_CORE_CTRL, &ccm[chip]);
			(void)cs35l41_read(chip, CS35L41_PWR_CTRL1, &pwr1[chip]);
			(void)cs35l41_read(chip, CS35L41_PLL_CLK_CTRL, &pll[chip]);
		}
		darwin_say("cs35l41: STOP READBACK c0(CCM=%#x PWR1=%#x PLL=%#x) c1(CCM=%#x PWR1=%#x PLL=%#x)\n",
		    ccm[0], pwr1[0], pll[0], ccm[1], pwr1[1], pll[1]);
	}
	darwin_say("cs35l41: both amplifiers stopped: muted, GLOBAL_EN off, ASP disabled\n");
}

bool
darwin_cs35l41_start(void)
{
	if (!amplifiers_prepared || amplifiers_broken) {
		return false;
	}
	if (amplifiers_started) {
		return true;
	}
	if (prot_mode == 3) {
		/* If DSPs are already loaded and running (resuming after a sound=4 quiet gap), do not reload. */
		if ((prot_running_mask & 3u) == 3u) {
			bool resumed = true;

			for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS && resumed; chip++) {
				uint32_t sts = 0;

				if (!cs35l41_update_bits(chip, CS35L41_GLOBAL_CLK_CTRL, CS35L41_GLOBAL_FS_MASK,
				    CS35L41_GLOBAL_FS_48K, true) ||
				    !cs35l41_update_bits(chip, CS35L41_SP_ENABLES, CS35L41_SP_ENABLE_RX,
				    CS35L41_SP_ENABLE_RX, true) ||
				    !cs35l41_set_volume_chip(chip, amplifier_volume) ||
				    !cs35l41_apply_patch(chip, pup_patch, sizeof(pup_patch) / sizeof(pup_patch[0])) ||
				    !cs35l41_update_bits(chip, CS35L41_PWR_CTRL1, CS35L41_GLOBAL_EN,
				    CS35L41_GLOBAL_EN, true) ||
				    !cs35l41_prot_mbox(chip, CS35L41_PROT_CMD_RESUME, &sts) ||
				    !cs35l41_write_check(chip, CS35L41_DAC_PCM1_SRC, CS35L41_DAC_SRC_DSP, 0x7fu)) {
					darwin_say("cs35l41: CSPL resume from pause failed on chip %u; reloading\n", chip);
					resumed = false;
				} else {
					amplifiers[chip].started = true;
				}
			}
			if (resumed) {
				amplifiers_started = true;
				darwin_say("cs35l41: CSPL PROTECTION RESUMED from warm pause on both amplifiers\n");
				return true;
			}
			cs35l41_quiesce_chips();
			amplifiers_broken = false;
			for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
				amplifiers[chip].prepared = true;
			}
		}

		bool ok = true;

		for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS && ok; chip++) {
			prot_enabled = true;
			if (!cs35l41_update_bits(chip, CS35L41_GLOBAL_CLK_CTRL, CS35L41_GLOBAL_FS_MASK,
			    CS35L41_GLOBAL_FS_48K, true) ||
			    !cs35l41_update_bits(chip, CS35L41_SP_FORMAT, CS35L41_SP_FORMAT_MASK,
			    CS35L41_SP_FORMAT_16_I2S, true) ||
			    !cs35l41_update_bits(chip, CS35L41_SP_RX_WL, 0x3fu, CS35L41_RX_WL_16, true) ||
			    !cs35l41_update_bits(chip, CS35L41_SP_FRAME_RX_SLOT, CS35L41_RX_SLOTS_MASK,
			    chip == 0 ? CS35L41_RX_SLOTS_LEFT : CS35L41_RX_SLOTS_RIGHT, true) ||
			    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_OPENLOOP,
			    CS35L41_PLL_OPENLOOP, false) ||
			    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_REFCLK_MASK,
			    CS35L41_PLL_REFCLK_1M536, false) ||
			    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_CLK_EN, 0, false) ||
			    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_CLK_SEL, 0, false) ||
			    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_OPENLOOP, 0, false) ||
			    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_CLK_EN,
			    CS35L41_PLL_CLK_EN, true) ||
			    !cs35l41_update_bits(chip, CS35L41_PWR_CTRL3, CS35L41_CLASSH_EN,
			    CS35L41_CLASSH_EN, true) ||
			    !cs35l41_update_bits(chip, CS35L41_SP_ENABLES, CS35L41_SP_ENABLE_RX,
			    CS35L41_SP_ENABLE_RX, true) ||
			    !cs35l41_set_volume_chip(chip, amplifier_volume)) {
				darwin_say("cs35l41: prot chip %u ASP/I2S pre-setup failed\n", chip);
				ok = false;
				break;
			}
			if (!cs35l41_prot_start_chip(chip)) {
				ok = false;
				break;
			}
		}
		if (ok) {
			/* Main AMP sequence from the vendor .ko: PUP patch + GLOBAL_EN=1, then CSPL RESUME. */
			for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
				uint32_t status1 = 0, pwr1 = 0, i = 0, sts = 0;

				if (!cs35l41_apply_patch(chip, pup_patch, sizeof(pup_patch) / sizeof(pup_patch[0])) ||
				    !cs35l41_update_bits(chip, CS35L41_PWR_CTRL1, CS35L41_GLOBAL_EN,
				    CS35L41_GLOBAL_EN, true)) {
					ok = false;
					break;
				}
				for (i = 0; i < 100; i++) {
					(void)cs35l41_read(chip, CS35L41_IRQ1_STATUS1, &status1);
					if (status1 & 0x01000000u) {
						break;
					}
					sleep_ms(1);
				}
				(void)cs35l41_read(chip, CS35L41_PWR_CTRL1, &pwr1);
				darwin_say("cs35l41: prot chip %u GLOBAL_EN=1: PWR1 %#x status1 %#x (PUP_DONE %d after %u ms)\n",
				    chip, pwr1, status1, (status1 & 0x01000000u) != 0, i);
				(void)cs35l41_prot_mbox(chip, CS35L41_PROT_CMD_RESUME, &sts);
				(void)cs35l41_prot_mbox(chip, CS35L41_PROT_CMD_OUT_ENABLE, &sts);
				(void)cs35l41_write_check(chip, CS35L41_DAC_PCM1_SRC, CS35L41_DAC_SRC_DSP, 0x7fu);
				amplifiers[chip].started = true;
				(void)cs35l41_read(chip, CS35L41_IRQ1_STATUS1, &amplifiers[chip].status1);
			}
		}
		if (ok) {
			amplifiers_started = true;
			darwin_say("cs35l41: CSPL PROTECTION PLAYBACK ACTIVE on both amplifiers (DSP path, volume %#x)\n",
			    amplifier_volume);
			return true;
		}
		darwin_say("cs35l41: CSPL protection start failed; FALLING BACK to direct ASP path\n");
		cs35l41_quiesce_chips();
		amplifiers_broken = false;
		for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
			amplifiers[chip].prepared = true;
			(void)cs35l41_write(chip, CS35L41_DAC_PCM1_SRC, CS35L41_DAC_SRC_ASP);
		}
	}
	for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
		uint32_t status1 = 0, status4 = 0;
		uint32_t fmt = 0, slots = 0, pll = 0, en = 0, dac = 0, pwr1 = 0, pwr2 = 0, vol = 0;

		if (!amplifiers[chip].prepared) {
			return false;
		}
		if (!cs35l41_update_bits(chip, CS35L41_GLOBAL_CLK_CTRL, CS35L41_GLOBAL_FS_MASK,
		    CS35L41_GLOBAL_FS_48K, true) ||
		    !cs35l41_update_bits(chip, CS35L41_SP_FORMAT, CS35L41_SP_FORMAT_MASK,
		    CS35L41_SP_FORMAT_16_I2S, true) ||
		    !cs35l41_update_bits(chip, CS35L41_SP_RX_WL, 0x3fu, CS35L41_RX_WL_16, true) ||
		    !cs35l41_update_bits(chip, CS35L41_SP_FRAME_RX_SLOT, CS35L41_RX_SLOTS_MASK,
		    chip == 0 ? CS35L41_RX_SLOTS_LEFT : CS35L41_RX_SLOTS_RIGHT, true) ||
		    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_OPENLOOP,
		    CS35L41_PLL_OPENLOOP, false) ||
		    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_REFCLK_MASK,
		    CS35L41_PLL_REFCLK_1M536, false) ||
		    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_CLK_EN, 0, false) ||
		    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_CLK_SEL, 0, false) ||
		    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_OPENLOOP, 0, false) ||
		    !cs35l41_update_bits(chip, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_CLK_EN,
		    CS35L41_PLL_CLK_EN, true) ||
		    !cs35l41_update_bits(chip, CS35L41_PWR_CTRL3, CS35L41_CLASSH_EN,
		    CS35L41_CLASSH_EN, true) ||
		    cs35l41_write_check(chip, CS35L41_DAC_PCM1_SRC, CS35L41_DAC_SRC_ASP, 0x7fu) ||
		    !cs35l41_update_bits(chip, CS35L41_SP_ENABLES, CS35L41_SP_ENABLE_RX,
		    CS35L41_SP_ENABLE_RX, true) ||
		    !cs35l41_set_volume_chip(chip, amplifier_volume) ||
		    !cs35l41_update_bits(chip, CS35L41_PWR_CTRL2, CS35L41_AMP_EN,
		    CS35L41_AMP_EN, true) ||
		    !cs35l41_apply_patch(chip, pup_patch, sizeof(pup_patch) / sizeof(pup_patch[0])) ||
		    !cs35l41_update_bits(chip, CS35L41_PWR_CTRL1, CS35L41_GLOBAL_EN,
		    CS35L41_GLOBAL_EN, true)) {
			darwin_say("cs35l41: amplifier %u did not start\n", chip);
			goto fail;
		}
		sleep_ms(3);
		(void)cs35l41_read(chip, CS35L41_IRQ1_STATUS1, &status1);
		(void)cs35l41_read(chip, CS35L41_IRQ1_STATUS4, &status4);
		(void)cs35l41_read(chip, CS35L41_SP_FORMAT, &fmt);
		(void)cs35l41_read(chip, CS35L41_SP_FRAME_RX_SLOT, &slots);
		(void)cs35l41_read(chip, CS35L41_PLL_CLK_CTRL, &pll);
		(void)cs35l41_read(chip, CS35L41_SP_ENABLES, &en);
		(void)cs35l41_read(chip, CS35L41_DAC_PCM1_SRC, &dac);
		(void)cs35l41_read(chip, CS35L41_PWR_CTRL1, &pwr1);
		(void)cs35l41_read(chip, CS35L41_PWR_CTRL2, &pwr2);
		(void)cs35l41_read(chip, CS35L41_AMP_DIG_VOL_CTRL, &vol);
		amplifiers[chip].status1 = status1;
		amplifiers[chip].started = true;
		darwin_say("cs35l41: amplifier %u started: PWR %#x/%#x, SP_FORMAT %#x slots %#x PLL %#x EN %#x DAC %#x "
		    "VOL %#x; status1 %#x status4 %#x\n",
		    chip, pwr1, pwr2, fmt, slots, pll, en, dac, vol, status1, status4);
	}
	amplifiers_started = true;
	darwin_say("cs35l41: BOTH AMPLIFIERS STARTED: I2S slave 48 kHz / 16-bit, direct ASP path, volume %#x\n",
	    amplifier_volume);
	return true;

fail:
	amplifiers_broken = true;
	cs35l41_quiesce_chips();
	return false;
}

bool
darwin_cs35l41_volume(uint32_t below, uint32_t step_ms)
{
	(void)step_ms;
	if (!amplifiers_prepared || amplifiers_broken) {
		return false;
	}
	if (below > CS35L41_AMP_VOL_MUTE) {
		below = CS35L41_AMP_VOL_MUTE;
	}
	amplifier_volume = below;
	for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
		if (!amplifiers[chip].started) {
			continue;
		}
		if (!cs35l41_set_volume_chip(chip, below)) {
			amplifiers_broken = true;
			cs35l41_quiesce_chips();
			return false;
		}
	}
	darwin_say("cs35l41: volume set to %u eighths of a dB below full scale (%u.%03u dB)\n",
	    below, below / 8, below % 8 * 125);
	return true;
}

bool
darwin_cs35l41_healthy(void)
{
	if (!amplifiers_prepared) {
		return false;
	}
	if (amplifiers_broken) {
		return false;
	}
	for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
		uint32_t status1 = 0;

		if (!amplifiers[chip].started) {
			continue;
		}
		if (!cs35l41_read(chip, CS35L41_IRQ1_STATUS1, &status1)) {
			darwin_say("cs35l41: amplifier %u status could not be read; powering both down\n", chip);
			amplifiers_broken = true;
			cs35l41_quiesce_chips();
			return false;
		}
		amplifiers[chip].status1 = status1;
		if (status1 & CS35L41_IRQ1_FATAL) {
			darwin_say("cs35l41: amplifier %u reports fault status1 %#x; powering both down\n", chip, status1);
			amplifiers_broken = true;
			cs35l41_quiesce_chips();
			return false;
		}
	}
	return true;
}

uint32_t
darwin_cs35l41_monitor(bool tell)
{
	(void)tell;
	return 0;
}

void
darwin_cs35l41_quiesce(void)
{
	if (amplifiers_started) {
		cs35l41_quiesce_chips();
	}
	if (prot_running_mask != 0) {
		for (uint32_t chip = 0; chip < CS35L41_CHIPS; chip++) {
			cs35l41_prot_stop_chip(chip);
		}
	}
}

void
darwin_cs35l41_init(void)
{
	int32_t asked = 0;
	int32_t prot_asked = 0;

	/*
	 * cs35l41_prot=1 loads WMFW + .bin into both DSPs and reads back headers without starting cores;
	 * cs35l41_prot=2 also starts both cores, checks CSPL mailbox PAUSE/RESUME and shuts down cleanly.
	 * Either mode is standalone (implies basic identify + OTP prepare on both amplifiers) and
	 * restores clocks, pins and VA supply afterwards, so cs35l41=N does not need to be given too.
	 */
	if (darwin_board_has(DARWIN_HAS_SPEAKER_CS35L41) &&
	    PE_parse_boot_argn("cs35l41_prot", &prot_asked, sizeof(prot_asked)) && prot_asked != 0) {
		if (prot_asked < 1 || prot_asked > 3) {
			darwin_say("cs35l41: unsupported cs35l41_prot=%d (use 1 load-only, 2 core+mailbox, 3 playback)\n",
			    prot_asked);
			return;
		}
		prot_mode = (uint32_t)prot_asked;
		prot_enabled = prot_asked == 3;
		if (prot_asked == 3) {
			darwin_say("cs35l41: cs35l41_prot=3 set: sound=3/4 playback uses CSPL protection (with direct ASP fallback)\n");
			return;
		}
		if (darwin_board()->pins.tlmm == 0 || darwin_board()->clocks.gcc == 0 ||
		    tlmm == 0 && (tlmm = ml_io_map(darwin_board()->pins.tlmm + WIRED->tlmm_offset, TLMM_SIZE)) == 0 ||
		    gcc == 0 && (gcc = ml_io_map(darwin_board()->clocks.gcc, GCC_SIZE)) == 0 ||
		    !cs35l41_bus_up() || !cs35l41_identify_all()) {
			darwin_say("cs35l41: cs35l41_prot bus/identify setup failed\n");
			cs35l41_power_off();
			return;
		}
		for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
			if (!cs35l41_prepare_chip(chip)) {
				darwin_say("cs35l41: cs35l41_prot prepare failed on chip %u\n", chip);
				cs35l41_power_off();
				return;
			}
		}
		if (prot_asked <= 2) {
			(void)cs35l41_prot_run_probe((uint32_t)prot_asked);
			cs35l41_power_off();
			for (uint32_t chip = 0; chip < CS35L41_CHIPS; chip++) {
				amplifiers[chip].present = false;
				amplifiers[chip].prepared = false;
				amplifiers[chip].started = false;
			}
		}
		return;
	}

	/* boot-arg cs35l41: -1 looks at clocks and pins, 1 identifies both amplifiers via GENI FIFO or GPIO SPI mode 0, 2
	 * initializes both amplifiers with REVB0 errata, OTP calibration and boost while leaving the output stage off. */
	if (!darwin_board_has(DARWIN_HAS_SPEAKER_CS35L41) ||
	    !PE_parse_boot_argn("cs35l41", &asked, sizeof(asked)) || asked == 0) {
		return;
	}
	if (asked != -1 && asked != 1 && asked != 2) {
		darwin_say("cs35l41: unsupported cs35l41=%d (use -1 to look, 1 to identify, 2 to initialize)\n", asked);
		return;
	}
	if (darwin_board()->pins.tlmm == 0 || darwin_board()->clocks.gcc == 0) {
		darwin_say("cs35l41: disabled: the SoC file has no pins { } or clocks { }\n");
		return;
	}

	tlmm = ml_io_map(darwin_board()->pins.tlmm + WIRED->tlmm_offset, TLMM_SIZE);
	gcc = ml_io_map(darwin_board()->clocks.gcc, GCC_SIZE);
	if (tlmm == 0 || gcc == 0) {
		darwin_say("cs35l41: the pin controller or clock controller could not be mapped\n");
		return;
	}
	if (asked == -1) {
		cs35l41_look();
		return;
	}
	if (!cs35l41_bus_up()) {
		return;
	}
	bool ok = cs35l41_identify_all();
	if (ok && asked == 2) {
		for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
			if (!cs35l41_prepare_chip(chip)) {
				ok = false;
				darwin_say("cs35l41: initialization failed on amplifier %u\n", chip);
				break;
			}
		}
	}
	if (ok) {
		for (uint32_t chip = 0; chip < WIRED->count && chip < CS35L41_CHIPS; chip++) {
			if (amplifiers[chip].present) {
				cs35l41_show_regs(chip);
			}
		}
	}
	darwin_say("cs35l41: cs35l41=%d finished: %s via %s; restoring pins, clocks and supply\n",
	    asked, ok ? (asked == 2 ? "both amplifiers initialized" : "both amplifiers identified") : "FAILED",
	    bitbang_mode ? "GPIO SPI mode 0" : "GENI SPI");
	cs35l41_power_off();
	for (uint32_t chip = 0; chip < CS35L41_CHIPS; chip++) {
		amplifiers[chip].present = false;
		amplifiers[chip].prepared = false;
		amplifiers[chip].started = false;
	}
	amplifiers_prepared = false;
	amplifiers_started = false;
	amplifiers_broken = false;
}
