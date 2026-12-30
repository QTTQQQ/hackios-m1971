/*
 * Goodix GT9886 (Normandy) on the Meizu 16s QUP17 GENI-I2C controller.
 *
 * The board supplies the M1971 pin, clock, regulator and coordinate data. The Sensor-ID-specific
 * normal configuration is read from the Darwin root image at fw/goodix_cfg_group.bin. This driver
 * does not contain any vendor configuration bytes.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/board/input.h>
#include <sys/systm.h>

static vm_offset_t tlmm;

#include "kernel.h"
#include "board.h"
#include "mmio.h"
#include "time.h"
#include "cmd_db.h"
#include "geni_i2c.h"
#include "gt9886_config.h"
#include "gt9886_report.h"
#include "log.h"
#include "qcom_cc.h"
#include "rpmh.h"

#define DARWIN_TLMM tlmm
#include "tlmm.h"

extern const uint8_t *darwin_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);

#define WIRED (&darwin_board()->touch_geni_i2c)
#define PIN_SDA ((unsigned)WIRED->sda)
#define PIN_SCL ((unsigned)WIRED->scl)
#define PIN_IRQ ((unsigned)WIRED->interrupt)
#define PIN_RESET ((unsigned)WIRED->reset)
#define ADDRESS ((uint8_t)WIRED->address)
#define GCC_SIZE 0x100000UL
#define RSC_SIZE 0x10000UL
#define VRM_VOLTAGE 0
#define VRM_ENABLE 4
#define VRM_MODE 8
#define VRM_MODE_LDO_HPM 7
#define GT9886_DOZE_DISABLE 0xaau
#define GT9886_DOZE_CLOSE_OK 0xbbu
#define GT9886_DOZE_ENABLE 0xccu
#define CLOCK_OFF (1u << 31)
#define XO_HZ 19200000u

#define GT9886_COMMAND_READY 0xffu
#define GT9886_COMMAND_START_CFG 0x80u
#define GT9886_COMMAND_CFG_READY 0x82u
#define GT9886_COMMAND_END_CFG 0x83u
#define GT9886_DOZE_CTRL 0x30f0u
#define GT9886_DOZE_STAT 0x3100u
#define GT9886_DOZE_OFF 0xaau
#define GT9886_DOZE_OFF_OK 0xbbu
#define GT9886_DOZE_ON 0xccu
#define GT9886_REQUEST_REG 0x6f6du
#define GT9886_POLL_US 8000u
#define GT9886_LIFT_US 250000u

static vm_offset_t gcc, rsc, cmd_db;
static struct darwin_geni_i2c bus;
static struct darwin_cc gcc_cc = { .name = "gcc" };
static struct darwin_cc_journal gcc_journal;
static struct darwin_gt9886_config config;
static bool leaving, busy, started, starter_live;
static uint32_t supply_at, panel_x, panel_y, flip;
static uint16_t previous_active;
static uint64_t last_good_us;
static unsigned failed_reads, reports, touch_logs;
static unsigned report_debug_lines;
static struct { uint32_t x, y; } previous_position[DARWIN_GT9886_MAX_CONTACTS];
static struct { unsigned pin; uint32_t cfg, io; } saved_pins[4];
static unsigned saved_pin_count;

#define GCC_PHYS (darwin_board()->clocks.gcc)
#define GCC_VOTE (gcc + WIRED->vote_register)
#define GCC_M_AHB (gcc + WIRED->clocks[0])
#define GCC_S_AHB (gcc + WIRED->clocks[1])
#define GCC_SE_CBCR (gcc + WIRED->clocks[2])
#define GCC_SE_CMD (gcc + WIRED->clocks[2] + 0x04)
#define GCC_SE_DFSR (gcc + WIRED->clocks[2] + 0x18)
#define GCC_SE_PERF_CFG(n) (gcc + WIRED->clocks[2] + 0x20 + 4 * (n))
#define GCC_SE_PERF_M(n) (gcc + WIRED->clocks[2] + 0x60 + 4 * (n))
#define GCC_SE_PERF_N(n) (gcc + WIRED->clocks[2] + 0xa0 + 4 * (n))

static void
touch_wait_us(uint32_t us)
{
	if (__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
		spin_us(us);
	} else {
		sleep_us(us);
	}
}

static uint32_t
touch_rcg_rate(uint32_t cfg, uint32_t m, uint32_t not_n_minus_m)
{
	static const uint32_t parent[8] = { XO_HZ, 600000000u, 0, 0, 0, 0, 300000000u, 0 };
	uint64_t hz = parent[(cfg >> 8) & 7];
	uint32_t divider = cfg & 0x1f, mode = (cfg >> 12) & 3;

	if (divider != 0) {
		hz = hz * 2 / (divider + 1);
	}
	if (mode != 0) {
		uint32_t n = (~not_n_minus_m & 0xffff) + (m & 0xffff);
		if (n != 0) {
			hz = hz * (m & 0xffff) / n;
		}
	}
	return (uint32_t)hz;
}

static bool
touch_clocks_on(void)
{
	uint32_t votes = (1u << WIRED->votes[0]) | (1u << WIRED->votes[1]) | (1u << WIRED->votes[2]);
	uint32_t source_hz = 0, clock_select = 0, best_hz = UINT32_MAX;

	gcc_cc.base = gcc;
	if (!darwin_cc_votes_on(&gcc_journal, &gcc_cc, WIRED->vote_register, votes, "gt9886 qup17")) {
		return false;
	}
	if (rd(GCC_SE_DFSR) & 1) {
		for (uint32_t level = 0; level < 8; level++) {
			uint32_t hz = touch_rcg_rate(rd(GCC_SE_PERF_CFG(level)), rd(GCC_SE_PERF_M(level)), rd(GCC_SE_PERF_N(level)));
			if ((hz == 19200000u || hz == 32000000u) && hz < best_hz) {
				source_hz = hz;
				clock_select = level;
				best_hz = hz;
			}
		}
	} else {
		static const struct darwin_cc_rcg xo = { .source = 0, .halves = 2 };
		if (!darwin_cc_rcg_set(&gcc_journal, &gcc_cc, WIRED->clocks[2] + 4, &xo, 8, "gt9886 se")) {
			return false;
		}
		source_hz = XO_HZ;
	}
	if (source_hz == 0 || !darwin_cc_cbcr_ready(rd(GCC_M_AHB)) || !darwin_cc_cbcr_ready(rd(GCC_S_AHB)) ||
	    (rd(GCC_SE_CBCR) & CLOCK_OFF) != 0) {
		darwin_say("gt9886: QUP17 clocks have no supported GENI rate or did not turn on\n");
		return false;
	}
	bus.se.base = ml_io_map(WIRED->serial_engine, GENI_SE_SIZE);
	bus.se.name = "gt9886";
	bus.source_hz = source_hz;
	bus.clock_select = clock_select;
	if (bus.se.base == 0) {
		return false;
	}
	return darwin_geni_i2c_setup(&bus, 400000) == NULL;
}

static uint32_t
touch_rpmh_address(const char *name)
{
	const struct cmd_db_header *db = (const struct cmd_db_header *)cmd_db;

	if (db == NULL || !darwin_cmd_db_valid(db)) {
		return 0;
	}
	return darwin_cmd_db_address(db, darwin_board()->rpmh.cmd_db_size, name);
}

static bool
touch_supply_on(void)
{
	uint32_t base = touch_rpmh_address(WIRED->vtouch_supply);
	uint32_t address[3] = { base + VRM_VOLTAGE, base + VRM_ENABLE, base + VRM_MODE };
	uint32_t data[3] = { WIRED->vtouch_mv, 1, VRM_MODE_LDO_HPM };
	const char *problem;

	if (base == 0 || ((base >> 16) & 0xf) != 4) {
		darwin_say("gt9886: RPMh regulator %s was not found\n", WIRED->vtouch_supply);
		return false;
	}
	supply_at = base;
	darwin_rpmh_lock();
	problem = darwin_rpmh_send_rsc(rsc, darwin_board()->rpmh.tcs_offset, address, data, 3);
	darwin_rpmh_unlock();
	if (problem != NULL) {
		darwin_say("gt9886: RPMh vtouch on: %s\n", problem);
		return false;
	}
	darwin_say("gt9886: vtouch %s enabled at %u mV\n", WIRED->vtouch_supply, WIRED->vtouch_mv);
	return true;
}

static void
touch_supply_off(void)
{
	uint32_t address, off = 0;
	const char *problem;

	if (supply_at == 0) {
		return;
	}
	address = supply_at + VRM_ENABLE;
	problem = darwin_rpmh_send_shared(rsc, darwin_board()->rpmh.tcs_offset, &address, &off, 1,
	    __atomic_load_n(&leaving, __ATOMIC_SEQ_CST));
	if (problem != NULL) {
		darwin_say("gt9886: RPMh vtouch off: %s\n", problem);
	}
	supply_at = 0;
}

static void
touch_pins_save(void)
{
	const unsigned pins[] = { PIN_SDA, PIN_SCL, PIN_IRQ, PIN_RESET };

	for (unsigned i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
		saved_pins[i].pin = pins[i];
		saved_pins[i].cfg = rd(GPIO_CFG(pins[i]));
		saved_pins[i].io = rd(GPIO_IO(pins[i]));
	}
	saved_pin_count = sizeof(pins) / sizeof(pins[0]);
}

static void
touch_pins_restore(void)
{
	while (saved_pin_count != 0) {
		unsigned i = --saved_pin_count;
		wr(GPIO_IO(saved_pins[i].pin), saved_pins[i].io);
		wr(GPIO_CFG(saved_pins[i].pin), saved_pins[i].cfg);
	}
}

static void
touch_reset(void)
{
	gpio_output(PIN_RESET, false, PULL_NONE, 2);
	touch_wait_us(2000);
	gpio_output(PIN_RESET, true, PULL_NONE, 2);
	touch_wait_us(100000);
}

static bool
touch_command(uint8_t value, uint8_t expected)
{
	uint8_t bytes[3] = { value, 0, (uint8_t)(0u - value) }, answer[3];

	if (darwin_geni_i2c_write_reg16(&bus, ADDRESS, config.command_reg, bytes, sizeof(bytes)) != NULL) {
		return false;
	}
	for (unsigned retry = 0; retry < 30; retry++) {
		if (darwin_geni_i2c_read_reg16(&bus, ADDRESS, config.command_reg, answer, sizeof(answer)) != NULL) {
			return false;
		}
		if (answer[0] == expected) {
			return true;
		}
		if (answer[0] != value && answer[0] != 0xff) {
			return false;
		}
		touch_wait_us(10000);
	}
	return false;
}

static bool
touch_doze(bool enable)
{
	uint8_t value = enable ? GT9886_DOZE_ENABLE : GT9886_DOZE_DISABLE;
	uint8_t answer = 0;

	if (darwin_geni_i2c_write_reg16(&bus, ADDRESS, GT9886_DOZE_CTRL, &value, 1) != NULL) {
		return false;
	}
	if (enable) {
		return true;
	}
	touch_wait_us(1000);
	for (unsigned retry = 0; retry < 10; retry++) {
		if (darwin_geni_i2c_read_reg16(&bus, ADDRESS, GT9886_DOZE_STAT, &answer, 1) == NULL &&
		    answer == GT9886_DOZE_CLOSE_OK) {
			return true;
		}
		touch_wait_us(10000);
	}
	return false;
}

static bool
touch_identity(void)
{
	uint8_t version[128], pid[8] = { 0 }, sensor = 0, sum = 0;

	if (config.version_length > sizeof(version) ||
	    darwin_geni_i2c_read_reg16(&bus, ADDRESS, config.version_reg, version, config.version_length) != NULL ||
	    darwin_geni_i2c_read_reg16(&bus, ADDRESS, config.pid_reg, pid, config.pid_length) != NULL ||
	    darwin_geni_i2c_read_reg16(&bus, ADDRESS, config.sensor_reg, &sensor, 1) != NULL) {
		return false;
	}
	for (unsigned i = 0; i < config.version_length; i++) {
		sum = (uint8_t)(sum + version[i]);
	}
	sensor &= config.sensor_id_mask;
	if (sum != 0 || sensor != config.sensor_id || memcmp(pid, config.pid, config.pid_length) != 0) {
		darwin_say("gt9886: identity/config mismatch, PID %.8s sensor %u checksum %#x\n", pid, sensor, sum);
		return false;
	}
	darwin_say("gt9886: PID %.8s, sensor %u, firmware %02x.%02x.%02x.%02x\n", pid, sensor,
	    version[0], version[1], version[2], version[3]);
	return true;
}

static bool
touch_send_config(void)
{
	uint8_t command = 0;

	if (darwin_geni_i2c_read_reg16(&bus, ADDRESS, config.command_reg, &command, 1) != NULL || command != 0xff ||
	    !touch_command(0x80, 0x82) ||
	    darwin_geni_i2c_write_reg16(&bus, ADDRESS, config.cfg_reg, config.data, (uint32_t)config.length) != NULL ||
	    !touch_command(0x83, 0xff)) {
		return false;
	}
	return true;
}

static void
touch_contacts_release(void)
{
	for (unsigned id = 0; id < DARWIN_GT9886_MAX_CONTACTS; id++) {
		if (previous_active & (1u << id)) {
			darwin_touch_post(DARWIN_TOUCH_UP, id, previous_position[id].x, previous_position[id].y);
		}
	}
	previous_active = 0;
}

static void
touch_ack(void)
{
	uint8_t zero = 0;
	(void)darwin_geni_i2c_write_reg16(&bus, ADDRESS, config.coordinate_reg, &zero, 1);
}

static void
touch_frame_post(const struct darwin_gt9886_frame *frame)
{
	for (unsigned id = 0; id < DARWIN_GT9886_MAX_CONTACTS; id++) {
		bool was = (previous_active & (1u << id)) != 0;
		bool down = (frame->active & (1u << id)) != 0;

		if (!down) {
			if (was) {
				darwin_touch_post(DARWIN_TOUCH_UP, id, previous_position[id].x, previous_position[id].y);
			}
			continue;
		}
		uint32_t x = (uint32_t)frame->x[id] * 65535 / panel_x;
		uint32_t y = (uint32_t)frame->y[id] * 65535 / panel_y;
		if (flip & 1) x = 65535 - x;
		if (flip & 2) y = 65535 - y;
		darwin_touch_post(was ? DARWIN_TOUCH_MOVE : DARWIN_TOUCH_DOWN, id, x, y);
		previous_position[id].x = x;
		previous_position[id].y = y;
		if (!was && touch_logs++ < 16) {
			darwin_say("gt9886: touch down id=%u x=%u y=%u\n", id, x, y);
		}
	}
	previous_active = frame->active;
}

static void
touch_poll(void)
{
	uint8_t raw[4 + DARWIN_GT9886_MAX_CONTACTS * DARWIN_GT9886_POINT_BYTES] = { 0 };
	struct darwin_gt9886_frame frame;
	unsigned count;
	int parsed;
	const char *problem;

	problem = darwin_geni_i2c_read_reg16(&bus, ADDRESS, config.coordinate_reg, raw, DARWIN_GT9886_FIRST_BYTES);
	if (problem != NULL) {
		if (report_debug_lines++ < 16) darwin_say("gt9886: report header I2C error: %s\n", problem);
		goto bad;
	}
	if (report_debug_lines < 16) {
		darwin_say("gt9886: report header %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
		    raw[0], raw[1], raw[2], raw[3], raw[4], raw[5], raw[6], raw[7], raw[8], raw[9], raw[10], raw[11]);
		report_debug_lines++;
	}
	if (!(raw[0] & DARWIN_GT9886_READY) && !(raw[0] & DARWIN_GT9886_REQUEST)) {
		return;
	}
	count = raw[1] & 0x0f;
	if (count > DARWIN_GT9886_MAX_CONTACTS) {
		if (raw[0] & DARWIN_GT9886_READY) touch_ack();
		goto bad;
	}
	if (count > 1 && (problem = darwin_geni_i2c_read_reg16(&bus, ADDRESS,
	    (uint16_t)(config.coordinate_reg + DARWIN_GT9886_FIRST_BYTES), raw + DARWIN_GT9886_FIRST_BYTES,
	    (count - 1) * DARWIN_GT9886_POINT_BYTES)) != NULL) {
		if (report_debug_lines++ < 16) darwin_say("gt9886: report tail I2C error: %s\n", problem);
		goto bad;
	}
	parsed = darwin_gt9886_parse_frame(raw, count > 1 ? count * DARWIN_GT9886_POINT_BYTES + 4 : DARWIN_GT9886_FIRST_BYTES,
	    (uint16_t)panel_x, (uint16_t)panel_y, &frame);
	if (parsed == DARWIN_GT9886_NO_REPORT) {
		return;
	}
	if (parsed == DARWIN_GT9886_UNSUPPORTED_REQUEST) {
		uint8_t request = 0, zero = 0;
		if (darwin_geni_i2c_read_reg16(&bus, ADDRESS, GT9886_REQUEST_REG, &request, 1) == NULL) {
			if (request == 1) {
				(void)touch_doze(false);
				(void)touch_send_config();
				darwin_say("gt9886: hardware requested config, active scan left enabled\n");
			} else if (request == 3) {
				touch_contacts_release();
				touch_reset();
			}
			(void)darwin_geni_i2c_write_reg16(&bus, ADDRESS, GT9886_REQUEST_REG, &zero, 1);
		}
		return;
	}
	if (parsed != DARWIN_GT9886_REPORT) {
		if (raw[0] & DARWIN_GT9886_READY) touch_ack();
		goto bad;
	}
	failed_reads = 0;
	last_good_us = mach_absolute_time();
	reports++;
	touch_frame_post(&frame);
	touch_ack();
	return;
bad:
	if (failed_reads < 32) failed_reads++;
	if (failed_reads == 1) {
		darwin_say("gt9886: report read/decode failed (%u consecutive)\n", failed_reads);
	}
	if (failed_reads == 32 && previous_active != 0) {
		uint64_t elapsed;
		absolutetime_to_nanoseconds(mach_absolute_time() - last_good_us, &elapsed);
		if (elapsed >= 250000000) {
			touch_contacts_release();
			darwin_say("gt9886: lifted contacts after 250 ms without a valid report\n");
		}
	}
}

static void
touch_thread(__unused void *parameter, __unused wait_result_t result)
{
	unsigned tick = 0;

	while (!__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
		__atomic_store_n(&busy, true, __ATOMIC_SEQ_CST);
		touch_poll();
		__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
		if (++tick == 7500) {
			darwin_say("gt9886: %u valid reports, %u contacts currently down\n", reports,
			    __builtin_popcount(previous_active));
			tick = 0;
		}
		touch_wait_us(GT9886_POLL_US);
	}
	__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
	thread_terminate(current_thread());
}

static void
touch_rpmh_off(void)
{
	uint32_t address, off = 0;
	const char *problem;

	if (supply_at == 0) return;
	address = supply_at + VRM_ENABLE;
	problem = darwin_rpmh_send_shared(rsc, darwin_board()->rpmh.tcs_offset, &address, &off, 1,
	    __atomic_load_n(&leaving, __ATOMIC_SEQ_CST));
	if (problem != NULL) darwin_say("gt9886: vtouch off failed: %s\n", problem);
	supply_at = 0;
}

static void
touch_power_off(void)
{
	if (tlmm != 0 && supply_at != 0) gpio_output(PIN_RESET, false, PULL_NONE, 2);
	if (bus.se.base != 0) darwin_geni_i2c_release(&bus);
	if (gcc_journal.count != 0) (void)darwin_cc_undo(&gcc_journal);
	touch_rpmh_off();
	while (saved_pin_count != 0) {
		unsigned i = --saved_pin_count;
		wr(GPIO_IO(saved_pins[i].pin), saved_pins[i].io);
		wr(GPIO_CFG(saved_pins[i].pin), saved_pins[i].cfg);
	}
}

static void
gt9886_start_hardware(void)
{
	thread_t thread;
	uint64_t file_size = 0;
	const uint8_t *group;
	const struct darwin_board *b = darwin_board();
	unsigned pin_list[4];
	uint32_t source_hz = 0, clock_select = 0, best_hz = UINT32_MAX;

	if (b == NULL || WIRED->serial_engine == 0 || WIRED->vtouch_supply == NULL || WIRED->max_x == 0 || WIRED->max_y == 0) {
		darwin_say("gt9886: disabled: incomplete touch-geni-i2c board data\n");
		return;
	}
	group = darwin_image_file("fw", "goodix_cfg_group.bin", &file_size, NULL);
	if (group == NULL || file_size > 4096 ||
	    darwin_gt9886_select_config(group, (size_t)file_size, 1, &config) != DARWIN_GT9886_CFG_OK) {
		darwin_say("gt9886: missing or invalid fw/goodix_cfg_group.bin for Sensor ID 1\n");
		return;
	}
	panel_x = WIRED->max_x;
	panel_y = WIRED->max_y;
	PE_parse_boot_argn("touch_flip", &flip, sizeof(flip));
	tlmm = ml_io_map(b->pins.tlmm + WIRED->tlmm_offset, 0x100000UL);
	gcc = ml_io_map(b->clocks.gcc, GCC_SIZE);
	rsc = ml_io_map(b->rpmh.rsc, RSC_SIZE);
	cmd_db = ml_io_map_wcomb(b->rpmh.cmd_db, b->rpmh.cmd_db_size);
	if (tlmm == 0 || gcc == 0 || rsc == 0 || cmd_db == 0) {
		darwin_say("gt9886: TLMM, GCC or RPMh mappings unavailable\n");
		return;
	}
	pin_list[0] = PIN_SDA; pin_list[1] = PIN_SCL; pin_list[2] = PIN_IRQ; pin_list[3] = PIN_RESET;
	for (unsigned i = 0; i < 4; i++) {
		saved_pins[i].pin = pin_list[i];
		saved_pins[i].cfg = rd(GPIO_CFG(pin_list[i]));
		saved_pins[i].io = rd(GPIO_IO(pin_list[i]));
	}
	saved_pin_count = 4;
	gpio_output(PIN_RESET, false, PULL_NONE, 2);
	{
		uint32_t base = darwin_cmd_db_address((const struct cmd_db_header *)cmd_db, b->rpmh.cmd_db_size, WIRED->vtouch_supply);
		uint32_t address[3] = { base + VRM_VOLTAGE, base + VRM_ENABLE, base + VRM_MODE };
		uint32_t data[3] = { WIRED->vtouch_mv, 1, VRM_MODE_LDO_HPM };
		const char *problem;
		if (base == 0 || ((base >> 16) & 0xf) != 4) {
			darwin_say("gt9886: RPMh regulator %s missing or not a voltage regulator\n", WIRED->vtouch_supply);
			goto failed;
		}
		supply_at = base;
		darwin_rpmh_lock();
		problem = darwin_rpmh_send_rsc(rsc, b->rpmh.tcs_offset, address, data, 3);
		darwin_rpmh_unlock();
		if (problem != NULL) {
			darwin_say("gt9886: vtouch enable failed: %s\n", problem);
			goto failed;
		}
	}
	touch_wait_us(100000);
	gcc_cc.base = gcc;
	{
		uint32_t votes = (1u << WIRED->votes[0]) | (1u << WIRED->votes[1]) | (1u << WIRED->votes[2]);
		if (!darwin_cc_votes_on(&gcc_journal, &gcc_cc, WIRED->vote_register, votes, "gt9886 qup17")) goto failed;
	}
	if (rd(gcc + WIRED->clocks[2] + 0x18) & 1) {
		for (uint32_t level = 0; level < 8; level++) {
			uint32_t cfg = rd(gcc + WIRED->clocks[2] + 0x20 + 4 * level);
			uint32_t m = rd(gcc + WIRED->clocks[2] + 0x60 + 4 * level);
			uint32_t n = rd(gcc + WIRED->clocks[2] + 0xa0 + 4 * level);
			uint32_t rate = touch_rcg_rate(cfg, m, n);
			if ((rate == 19200000 || rate == 32000000) && rate < best_hz) {
				source_hz = rate;
				clock_select = level;
				best_hz = rate;
			}
		}
	} else {
		static const struct darwin_cc_rcg xo = { .source = 0, .halves = 2 };
		if (!darwin_cc_rcg_set(&gcc_journal, &gcc_cc, WIRED->clocks[2] + 4, &xo, 8, "gt9886 se")) goto failed;
		source_hz = XO_HZ;
	}
	if (source_hz == 0 || !darwin_cc_cbcr_ready(rd(gcc + WIRED->clocks[0])) ||
	    !darwin_cc_cbcr_ready(rd(gcc + WIRED->clocks[1])) || (rd(gcc + WIRED->clocks[2]) & CLOCK_OFF)) {
		darwin_say("gt9886: QUP17 branches did not start at a supported source rate\n");
		goto failed;
	}
	bus.se.base = ml_io_map(WIRED->serial_engine, GENI_SE_SIZE);
	bus.se.name = "gt9886";
	bus.source_hz = source_hz;
	bus.clock_select = clock_select;
	if (bus.se.base == 0 || darwin_geni_i2c_setup(&bus, 400000) != NULL) goto failed;
	gpio_configure(PIN_SDA, 1, PULL_NONE, 2, false);
	gpio_configure(PIN_SCL, 1, PULL_NONE, 2, false);
	gpio_configure(PIN_IRQ, 0, PULL_UP, 2, false);
	touch_reset();
	if (!touch_doze(false) || !touch_identity() || !touch_send_config()) {
		darwin_say("gt9886: config initialization failed\n");
		goto failed;
	}
	touch_wait_us(500000);
	darwin_say("gt9886: config accepted, active scan left enabled for polling\n");
	last_good_us = mach_absolute_time();
	started = true;
	darwin_say("gt9886: config accepted, touch ready on GENI I2C, %u x %u\n", panel_x, panel_y);
	if (kernel_thread_start(touch_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		started = false;
		darwin_say("gt9886: unable to start report thread\n");
		goto failed;
	}
	return;
failed:
	touch_power_off();
	started = false;
}

static void
gt9886_delayed_start(__unused void *parameter, __unused wait_result_t result)
{
	uint32_t delay_ms = 15000;

	(void)PE_parse_boot_argn("touchscreen_delay_ms", &delay_ms, sizeof(delay_ms));
	darwin_say("gt9886: delaying controller bring-up by %u ms after board init\n", delay_ms);
	while (delay_ms != 0 && !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
		uint32_t pause_ms = delay_ms > 100 ? 100 : delay_ms;
		sleep_us(pause_ms * 1000);
		delay_ms -= pause_ms;
	}
	if (!__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
		__atomic_store_n(&busy, true, __ATOMIC_SEQ_CST);
		gt9886_start_hardware();
		__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
	}
	__atomic_store_n(&starter_live, false, __ATOMIC_SEQ_CST);
	thread_terminate(current_thread());
}

void
darwin_gt9886_i2c_init(void)
{
	int32_t enabled = 0;
	thread_t thread;

	if (!PE_parse_boot_argn("touchscreen", &enabled, sizeof(enabled)) || enabled != 1) return;
	started = true;
	starter_live = true;
	if (kernel_thread_start(gt9886_delayed_start, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
		return;
	}
	started = false;
	starter_live = false;
	darwin_say("gt9886: unable to start deferred bring-up thread\n");
}

void
darwin_gt9886_i2c_quiesce(void)
{
	if (!started) return;
	__atomic_store_n(&leaving, true, __ATOMIC_SEQ_CST);
	for (unsigned i = 0; i < 250 && (__atomic_load_n(&busy, __ATOMIC_SEQ_CST) ||
	    __atomic_load_n(&starter_live, __ATOMIC_SEQ_CST)); i++) spin_us(1000);
	touch_power_off();
	started = false;
}
