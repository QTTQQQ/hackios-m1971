/*
 * The battery, as the phone's resident UEFI reports it (feature battery-uefi).
 *
 * On a phone whose charger is behind the audio DSP (qcom,battery-charger over PMIC GLINK) rather
 * than a fuel gauge of its own, the resident UEFI carries Qualcomm's charger drivers.  xnuloader owns that firmware context on core 0,
 * polls it, and publishes a read-only cache; XNU only consumes that cache.
 * Charger limits and JEITA protection therefore remain firmware-owned.
 *
 * What is read is only believed while it is new: a cache whose loader has stopped polling still looks whole, and
 * an audio DSP that has stopped answering simply says nothing more. The source in use that has said nothing new
 * for BATTERY_QUIET_SECONDS is taken for quiet: its temperature is no longer handed out (-273), which the
 * flashlight's guard takes for trouble (darwin_battery_went_quiet()), and this is said once, and once again when
 * it speaks again. A quiet audio DSP gives way to the loader's cache while that is new.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/board/input.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "kernel.h"
#include "board.h"
#include "battery_core.h"
#include "mmio.h"
#include "spmi.h"
#include "qcom_vreg.h"
/* what is said goes to the loader's log as it is said, and to the kernel's (board/log.h) */
#include "log.h"
#define printf darwin_say

#define LOADER_BATTERY_MAGIC            0x2154544142574452ULL
#define LOADER_BATTERY_VERSION          1
#define LOADER_BATTERY_VALID            (1u << 0)
#define LOADER_BATTERY_PRESENT          (1u << 1)
#define LOADER_BATTERY_CHARGER_PRESENT  (1u << 2)
#define LOADER_BATTERY_VOLTAGE_VALID    (1u << 3)
#define LOADER_BATTERY_CHARGING         (1u << 4)
#define LOADER_BATTERY_SOC_ESTIMATED    (1u << 5)
#define LOADER_PAGE_SIZE                0x4000UL

struct loader_battery {
	uint64_t magic;
	uint32_t version, size;
	volatile uint32_t sequence;
	uint32_t flags;
	int32_t soc_percent, voltage_mv, current_ma, temperature_c;
	uint32_t charger_action, polls, failures, reserved;
};

static volatile struct loader_battery *shared_battery;
static int battery_soc_percent = -1, battery_voltage_mv = -1, battery_current_ma;
static int battery_temperature_c = -273, battery_present, battery_charger_present;
static int battery_charging, battery_soc_estimated, battery_charger_action = -1;
static uint64_t battery_updates, battery_failures;

SYSCTL_NODE(_kern, OID_AUTO, darwin, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "the values Darwin' drivers keep");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_soc, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_soc_percent, 0, "battery state of charge, 0..100 percent, or -1 if unknown");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_voltage_mv, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_voltage_mv, 0, "battery voltage in millivolts, or -1 if unknown");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_current_ma, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_current_ma, 0, "battery current reported by Qualcomm firmware, in milliamps");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_temperature_c, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_temperature_c, 0, "battery temperature reported by Qualcomm firmware, in Celsius");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_present, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_present, 0, "1 if Qualcomm firmware reports a battery");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_charger_present, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_charger_present, 0, "1 if Qualcomm firmware reports an attached charger");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_charging, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_charging, 0, "1 while an attached charger is charging a non-full battery");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_soc_estimated, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_soc_estimated, 0, "1 only when SOC had to be estimated from voltage");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_charger_action, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_charger_action, 0, "last Qualcomm charger action, for diagnostics");

/* what was loaded so far is loaded before what follows (the loader writes the cache on another core) */
static inline void
barrier(void)
{
#if defined(__arm64__) || defined(__aarch64__)
	__asm__ volatile ("dmb ishld" ::: "memory");
#else
	__asm__ volatile ("" ::: "memory");     /* (the host tests on another processor) */
#endif
}

static bool
battery_snapshot(struct loader_battery *out)
{
	uint32_t before, after;

	for (unsigned retry = 0; retry < 4; retry++) {
		before = shared_battery->sequence;
		if (before & 1) continue;
		barrier();
		memcpy(out, (const void *)(uintptr_t)shared_battery, sizeof(*out));
		barrier();
		after = shared_battery->sequence;
		if (before == after && !(after & 1)) return true;
	}
	return false;
}

static int battery_source_dsp;

/*
 * When the source in use last said something new (mach_absolute_time): the loader's cache when its polls or its
 * sequence have moved on since the last look, the audio DSP's battery manager at every report. Written under
 * battery_report_lock; read without it (a 64-bit word: read whole).
 */
#define BATTERY_QUIET_SECONDS   60
static uint64_t battery_fresh_at;
static bool battery_heard;              /* the source in use has said something in this run */
static bool battery_quiet_said;         /* that it went quiet was said, and not yet that it speaks again */
static bool battery_dsp_gave_way;       /* the audio DSP went quiet and the loader's cache was passed on again */
static uint32_t loader_polls, loader_sequence;  /* the cache's at the last whole look */

static const char *
battery_source_name(void)
{
	return battery_source_dsp ? "the audio DSP's battery manager" : "xnuloader's cache";
}

/* nothing new from the source in use for BATTERY_QUIET_SECONDS, at `now` */
static bool
battery_silent_at(uint64_t now)
{
	uint64_t limit, fresh_at = __atomic_load_n(&battery_fresh_at, __ATOMIC_RELAXED);

	nanoseconds_to_absolutetime(BATTERY_QUIET_SECONDS * NSEC_PER_SEC, &limit);
	return __atomic_load_n(&battery_heard, __ATOMIC_RELAXED) && now > fresh_at && now - fresh_at >= limit;
}

/* The same, and said when it changes: once on going quiet, once on speaking again. */
static bool
battery_quiet(void)
{
	bool quiet = battery_silent_at(mach_absolute_time());

	if (__atomic_exchange_n(&battery_quiet_said, quiet, __ATOMIC_RELAXED) != quiet) {
		if (quiet) {
			printf("battery: nothing new from %s for %d s: the battery's temperature is taken for unknown until there is\n",
			    battery_source_name(), BATTERY_QUIET_SECONDS);
		} else {
			printf("battery: %s has news again: the battery's temperature is known again (%d C)\n", battery_source_name(),
			    battery_temperature_c);
		}
	}
	return quiet;
}

/*
 * A temperature that no cell has -- a thermistor open or shorted, a word of the firmware's status that is something
 * else (the loader passes it on unchecked), a number of the DSP's near the int's end -- is not a temperature: it is
 * taken for "not known" (-273). Taken as it was, a cell said to be at -400 C was cool enough for the flashlight's
 * guard, one at 6553 C kept the light off for good, and one near the int's end was multiplied past it for Darwin.
 */
#define BATTERY_COLDEST_C       (-40)
#define BATTERY_HOTTEST_C       100
static bool battery_temperature_was_known;      /* a temperature that can be was taken in this run */

static int
battery_plausible_c(int c)
{
	if (c < BATTERY_COLDEST_C || c > BATTERY_HOTTEST_C) {
		return -273;
	}
	__atomic_store_n(&battery_temperature_was_known, true, __ATOMIC_RELAXED);
	return c;
}

/* for others in the kernel (the flashlight's thermal guard): -273 while it is not known, or no longer */
int
darwin_battery_temperature(void)
{
	return battery_quiet() ? -273 : battery_temperature_c;
}

/*
 * For the flashlight's guard: a temperature known earlier in this run is no longer reported -- its source went
 * quiet holding one, or what it says now cannot be a temperature (battery_plausible_c()). Never true where no
 * battery was ever heard of, nor where no temperature that can be was ever said.
 */
bool
darwin_battery_went_quiet(void)
{
	return __atomic_load_n(&battery_temperature_was_known, __ATOMIC_RELAXED) &&
	       (battery_quiet() || battery_temperature_c == -273);
}

static int battery_shown_tenths = -1;   /* what iOS is shown, tenths of a percent (-1: nothing yet) */
/*
 * Boot-arg battery_shown=N (a test): iOS is shown N percent whatever the cell says, the rest (voltage, current, the
 * charger, the temperature) as it is -- for iOS's own low-battery alert at 19, an alert to look at on purpose
 * (the Metal plug-in's binning once left one out of most frames while a finger moved on it). The log's battery lines say N
 * as well.
 */
static uint32_t battery_shown_override = ~0u;

SYSCTL_INT(_kern_darwin, OID_AUTO, battery_shown, CTLFLAG_RD | CTLFLAG_LOCKED, &battery_shown_tenths, 0,
    "the charge iOS is shown, tenths of a percent: the firmware's when the voltage agrees, else the voltage's (-1 if none)");

extern void DarwinBatteryReport(const void *state, unsigned size);     /* iokit/Kernel/BoardBattery.cpp */

/*
 * How long the charge lasts, for Darwin's power source to say beside the percentage (battery_core.h has what is
 * said when; after the idea of the OnePlus Nord 2 port's piece 0701). The current of every reading that is handed
 * on, the loader's or the audio DSP's, goes into the one average; the charge is the gauge's count of it, or the full
 * charge the gauge has learnt at the percentage shown -- so a phone whose only source is the loader's cache, which
 * has neither, is never told a time, and one whose audio DSP reports is.
 * Boot-arg battery_time=0: nothing is averaged and nothing of it is said to Darwin, whose power source is then as
 * it was before this (no TimeRemaining, AvgTimeToEmpty or AvgTimeToFull at all).
 */
static struct bat_time battery_time;
static uint32_t battery_time_wanted = ~0u;      /* (~0: the boot-arg is not read yet) */
static int battery_minutes = BAT_TIME_UNKNOWN, battery_average_ma;
static int battery_time_said_way = 2;           /* which way the charge went when a time was last said in the log */
static int battery_full_uah;                    /* (below, with the audio DSP's other figures) */

SYSCTL_INT(_kern_darwin, OID_AUTO, battery_minutes, CTLFLAG_RD | CTLFLAG_LOCKED, &battery_minutes, 0,
    "minutes until the battery is empty, or full while it takes charge; -1 not known, -2 not worked out (battery_time=0)");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_average_ma, CTLFLAG_RD | CTLFLAG_LOCKED, &battery_average_ma, 0,
    "the battery's current averaged over about a minute, in milliamps, more than 0 while it takes charge");

/* What is handed on gets its minutes, and the average its look. Under battery_report_lock, as all of a report. */
static void
battery_time_tell(struct darwin_battery_state *state)
{
	uint64_t now_ns;
	int way, minutes;

	if (battery_time_wanted == ~0u) {
		battery_time_wanted = 1;
		PE_parse_boot_argn("battery_time", &battery_time_wanted, sizeof(battery_time_wanted));
	}
	if (!battery_time_wanted) {
		state->minutes_to_empty = state->minutes_to_full = battery_minutes = BAT_TIME_OFF;
		return;
	}
	absolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);
	way = bat_time_way(state->external, state->status);
	bat_time_look(&battery_time, way, state->current_ua, now_ns / NSEC_PER_MSEC);
	/* (no battery: no time. The average is the look's own way, which is this reading's unless its current cannot be) */
	minutes = state->present && battery_time.way == way ? bat_time_minutes(&battery_time,
	    bat_time_charge_uah(state->charge_uah, state->full_uah > 0 ? state->full_uah : battery_full_uah,
	    state->percent_hundredths), state->full_uah > 0 ? state->full_uah : battery_full_uah) : BAT_TIME_UNKNOWN;
	battery_average_ma = battery_time.average_ua / 1000;
	if (minutes >= 0 && battery_time_said_way != way) {
		/* (once each time the charge turns: what Darwin is told can be read beside it, userland's battery_test) */
		battery_time_said_way = way;
		printf("battery: at %d mA on average, %d min until it is %s: said to Darwin from here on\n", battery_average_ma,
		    minutes, way > 0 ? "full" : "empty");
	}
	battery_minutes = minutes;
	state->minutes_to_empty = way < 0 ? minutes : BAT_TIME_UNKNOWN;
	state->minutes_to_full = way > 0 ? minutes : BAT_TIME_UNKNOWN;
}

/*
 * DarwinBatteryReport() takes one caller at a time, and two threads call it: the loader's readings here and the audio DSP's
 * battery manager (darwin_battery_report()). Both at once had the service's properties replaced under the other's
 * update, or two power sources made at the first reading. The lock is held around each report, and the readings
 * here look again under it whether the DSP has taken over. The values kept for the sysctls and for the flashlight's
 * guard are taken under it too, with the look at which source is in use: the loader's readings took theirs after
 * the look, unlocked, and a report of the DSP's that came in between -- its first, or its first after it had gone
 * quiet -- was written over by the cache's, the DSP then the source and its temperature, its charge not the ones
 * kept until it reported again.
 */
static LCK_GRP_DECLARE(battery_lock_group, "darwin-battery");
static LCK_MTX_DECLARE(battery_report_lock, &battery_lock_group);
extern void darwin_tl(const char *format, ...) __printflike(1, 2);

/*
 * The firmware's reading as iOS's power source wants it (iokit/Kernel/BoardBattery.cpp): the charge judged by
 * darwin_battery_core.h, the current the other way round (iOS's is more than 0 while the battery takes charge), and
 * charging only while charge goes in -- on a computer's port the phone can draw more than the port gives, and is
 * then on a charger and not charging, as iOS says of a battery on hold. Not while the audio DSP's battery manager
 * reports (darwin_battery_report): it knows better.
 */
static void
battery_tell_ios(const struct loader_battery *sample)
{
	const int mv = (sample->flags & LOADER_BATTERY_VOLTAGE_VALID) ? sample->voltage_mv : -1;
	const int external = (sample->flags & LOADER_BATTERY_CHARGER_PRESENT) != 0;
	/* (a current that cannot be is none: battery_core.h, BAT_MOST_MA) */
	const int ma = sample->current_ma >= -BAT_MOST_MA && sample->current_ma <= BAT_MOST_MA ? sample->current_ma : 0;
	const int gaining = external && ma < BAT_GAINING_MA;
	struct darwin_battery_state state;

	if (battery_source_dsp) {
		return;
	}
	battery_shown_tenths = bat_shown_tenths(battery_shown_tenths,
	    bat_estimate_tenths(sample->soc_percent, (sample->flags & LOADER_BATTERY_SOC_ESTIMATED) != 0, mv, ma), gaining);
	if (battery_shown_override <= 100) {
		battery_shown_tenths = (int)battery_shown_override * 10;
	}
	memset(&state, 0, sizeof(state));
	state.size = sizeof(state);
	state.percent_hundredths = battery_shown_tenths * 10;
	state.voltage_uv = mv > 0 ? mv * 1000 : 0;
	state.current_ua = -ma * 1000;
	state.temperature_hundredths = battery_plausible_c(sample->temperature_c) * 100;
	state.present = (sample->flags & LOADER_BATTERY_PRESENT) != 0;
	state.external = external;
	/* (POWER_SUPPLY_STATUS_*: charging 1, discharging 2, not charging 3, full 4) */
	state.status = !external ? 2 : gaining ? 1 : battery_shown_tenths >= 1000 ? 4 : 3;
	lck_mtx_lock(&battery_report_lock);
	if (!battery_source_dsp) {
		battery_time_tell(&state);
		DarwinBatteryReport(&state, sizeof(state));
	}
	lck_mtx_unlock(&battery_report_lock);
	{
		uint64_t now_ns;

		/* (a line a look, beside the thermal ones: darwin/tools/frames.py shows what the battery did in each phase) */
		absolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);
		darwin_tl("tl: b at %llu shown %d mv %d ma %d c %d external %d\n", now_ns / 1000, battery_shown_tenths, mv,
		    -ma, battery_plausible_c(sample->temperature_c), external);
	}
}

/*
 * A look at the loader's cache. It is new when the loader has polled since the last look (its polls or its sequence
 * moved on; the loader polls every 5 seconds while the kernel runs, except while the kernel's own UFS list is in).
 * While the audio DSP's battery manager reports, the cache is only looked at: the DSP knows better, unless it has
 * gone quiet while the cache is new -- then the cache is passed on again, until the DSP speaks again.
 */
static void
battery_poll(void)
{
	struct loader_battery sample;
	bool fresh, taken_over = false;

	if (!battery_snapshot(&sample) || sample.magic != LOADER_BATTERY_MAGIC ||
	    sample.version != LOADER_BATTERY_VERSION || sample.size < sizeof(sample) ||
	    !(sample.flags & LOADER_BATTERY_VALID) || sample.soc_percent < 0 || sample.soc_percent > 100) {
		battery_failures++;
		return;
	}
	lck_mtx_lock(&battery_report_lock);
	fresh = loader_polls != sample.polls || loader_sequence != sample.sequence || !battery_heard;
	loader_polls = sample.polls;
	loader_sequence = sample.sequence;
	if (battery_source_dsp && fresh && battery_silent_at(mach_absolute_time())) {
		battery_source_dsp = 0;
		battery_dsp_gave_way = taken_over = true;
		/* (what is shown goes on from the DSP's last figure, not from the cache's of before the DSP spoke) */
		battery_shown_tenths = battery_soc_percent * 10;
	}
	if (battery_source_dsp) {
		lck_mtx_unlock(&battery_report_lock);
		return;
	}
	if (fresh) {
		__atomic_store_n(&battery_fresh_at, mach_absolute_time(), __ATOMIC_RELAXED);
		__atomic_store_n(&battery_heard, true, __ATOMIC_RELAXED);
	}
	/* (under the lock, with the look above: see battery_report_lock) */
	battery_soc_percent = sample.soc_percent;
	battery_voltage_mv = (sample.flags & LOADER_BATTERY_VOLTAGE_VALID) ? sample.voltage_mv : -1;
	battery_current_ma = sample.current_ma;
	battery_temperature_c = battery_plausible_c(sample.temperature_c);
	battery_present = (sample.flags & LOADER_BATTERY_PRESENT) != 0;
	battery_charger_present = (sample.flags & LOADER_BATTERY_CHARGER_PRESENT) != 0;
	battery_charging = (sample.flags & LOADER_BATTERY_CHARGING) != 0;
	battery_soc_estimated = (sample.flags & LOADER_BATTERY_SOC_ESTIMATED) != 0;
	battery_charger_action = (int)sample.charger_action;
	battery_updates++;
	lck_mtx_unlock(&battery_report_lock);
	if (taken_over) {
		/* (this says it, not battery_quiet(): the source is another now, and it is not quiet) */
		__atomic_store_n(&battery_quiet_said, false, __ATOMIC_RELAXED);
		printf("battery: nothing new from the audio DSP's battery manager for %d s: xnuloader's cache, which is new, is "
		    "passed on again\n", BATTERY_QUIET_SECONDS);
	}
	battery_tell_ios(&sample);
}

/*
 * What the audio DSP's battery manager says (bsd/dev/board/adsp.c, with adsp=1 unless battmgr=0):
 * the values that Android shows, from where Android takes them. They are kept here for the sysctls
 * and passed on to the power source that Darwin reads (iokit/Kernel/BoardBattery.cpp).
 */
static int battery_design_uah, battery_cycles;  /* (and battery_full_uah, above) */

SYSCTL_INT(_kern_darwin, OID_AUTO, battery_full_uah, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_full_uah, 0, "the battery's full charge as the fuel gauge has learnt it, in uAh (0 if unknown)");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_design_uah, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_design_uah, 0, "the battery's charge as designed, in uAh (0 if unknown)");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_cycles, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_cycles, 0, "the battery's charge cycles (0 if unknown)");
SYSCTL_INT(_kern_darwin, OID_AUTO, battery_from_dsp, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_source_dsp, 0, "1 when the values come from the audio DSP's battery manager");

struct battery_fg_bus {
	vm_offset_t chgr, batif, usbin, batt_soc, batt_info;
	vm_offset_t misc, tc, pdphy;
	uint32_t chgr_channel, usbin_channel, misc_channel, tc_channel, pdphy_channel;
};

static struct battery_fg_bus battery_fg_bus;
static bool battery_fg_active;
static bool battery_smb5_ready;
static vm_offset_t battery_smb5_usbin, battery_smb5_usbin_write;
static uint64_t battery_fg_reads, battery_fg_failures;

static bool
battery_fg_read(vm_offset_t observer, uint8_t reg, uint8_t *bytes, uint32_t count)
{
	const char *problem;

	if (observer == 0) {
		return false;
	}
	darwin_spmi_lock();
	problem = darwin_spmi_read(observer, reg, bytes, count);
	darwin_spmi_unlock();
	return problem == NULL;
}

/*
 * PM8150B SMB5 charging controls used by the mainline qcom_smbx driver.  These
 * are offsets inside SPMI peripherals 0x10 (CHGR), 0x13 (USBIN), and 0x16
 * (MISC).  The phone's live FDT gives the matching blocks at 0x1000, 0x1300,
 * and 0x1600 and sets fcc-max-ua to 4.15 A, usb-icl-ua to 3 A, and usb-ocl-ua
 * to 1.5 A.  AICL remains enabled below so an unsuitable source is reduced
 * before it collapses.
 */
#define SMB5_CHGR_FAST_CHARGE_CURRENT_CFG  0x61
#define SMB5_USBIN_CURRENT_LIMIT_CFG       0x70
#define SMB5_USBIN_AICL_OPTIONS_CFG        0x80
#define SMB5_MISC_WD_CFG                   0x51
#define SMB5_MISC_SNARL_BARK_BITE_WD_CFG   0x53
#define SMB5_MISC_AICL_RERUN_TIME_CFG      0x61

#define SMB5_CURRENT_STEP_UA               50000u
#define SMB5_FCC_MAX_UA                    4150000u
#define SMB5_USB_ICL_MAX_UA                3000000u
#define SMB5_USB_ICL_MIN_UA                500000u

static void
battery_smb5_update(vm_offset_t observer, vm_offset_t writer, uint8_t reg, uint8_t mask, uint8_t value,
    const char **problem)
{
	uint8_t old, new;

	if (*problem != NULL) {
		return;
	}
	darwin_spmi_lock();
	*problem = darwin_spmi_read(observer, reg, &old, 1);
	if (*problem == NULL) {
		new = (uint8_t)((old & (uint8_t)~mask) | (value & mask));
		*problem = darwin_spmi_write(writer, reg, new);
	}
	darwin_spmi_unlock();
}

/*
 * battery_chg=1 enables the M1971 PM8150B charging path.  The defaults are the
 * battery and USB limits in M1971's device tree.  usb_icl_ua and fcc_ua can
 * lower them for a slower source; this driver never raises them above the
 * values in the phone's own battery data.
 */
static void
battery_smb5_configure(const struct darwin_spmi *arb)
{
	uint32_t enabled = 0, usb_icl_ua = SMB5_USB_ICL_MAX_UA, fcc_ua = SMB5_FCC_MAX_UA;
	vm_offset_t chgr_write, usbin_write, misc_write;
	const char *problem = NULL;
	uint8_t value;

	PE_parse_boot_argn("battery_chg", &enabled, sizeof(enabled));
	if (!enabled) {
		return;
	}
	if (!battery_fg_bus.chgr || !battery_fg_bus.usbin || !battery_fg_bus.misc ||
	    battery_fg_bus.chgr_channel == UINT32_MAX || battery_fg_bus.usbin_channel == UINT32_MAX ||
	    battery_fg_bus.misc_channel == UINT32_MAX) {
		darwin_say("battery-chg: PM8150B CHGR/USBIN/MISC peripherals are incomplete; no limits written\n");
		return;
	}
	if (darwin_spmi_channel_owner(arb, battery_fg_bus.chgr_channel) != arb->system ||
	    darwin_spmi_channel_owner(arb, battery_fg_bus.usbin_channel) != arb->system ||
	    darwin_spmi_channel_owner(arb, battery_fg_bus.misc_channel) != arb->system) {
		darwin_say("battery-chg: this execution environment does not own the PM8150B charger channels\n");
		return;
	}
	chgr_write = darwin_spmi_map_write(arb, battery_fg_bus.chgr_channel);
	usbin_write = darwin_spmi_map_write(arb, battery_fg_bus.usbin_channel);
	misc_write = darwin_spmi_map_write(arb, battery_fg_bus.misc_channel);
	if (!chgr_write || !usbin_write || !misc_write) {
		darwin_say("battery-chg: the PM8150B SPMI write channels could not be mapped\n");
		return;
	}

	PE_parse_boot_argn("usb_icl_ua", &usb_icl_ua, sizeof(usb_icl_ua));
	PE_parse_boot_argn("fcc_ua", &fcc_ua, sizeof(fcc_ua));
	if (usb_icl_ua < SMB5_USB_ICL_MIN_UA || usb_icl_ua > SMB5_USB_ICL_MAX_UA ||
	    fcc_ua < SMB5_USB_ICL_MIN_UA || fcc_ua > SMB5_FCC_MAX_UA) {
		darwin_say("battery-chg: refused limits usb_icl_ua=%u fcc_ua=%u (USB %u..%u, battery %u..%u)\n",
		    usb_icl_ua, fcc_ua, SMB5_USB_ICL_MIN_UA, SMB5_USB_ICL_MAX_UA,
		    SMB5_USB_ICL_MIN_UA, SMB5_FCC_MAX_UA);
		return;
	}

	/* Start from the SMB5 initialization sequence used by mainline qcom_smbx. */
	battery_smb5_update(battery_fg_bus.misc, misc_write, SMB5_MISC_SNARL_BARK_BITE_WD_CFG, 0xff, 0, &problem);
	battery_smb5_update(battery_fg_bus.misc, misc_write, SMB5_MISC_WD_CFG, 0xc2, 0, &problem);
	/* Enable AICL and periodic reruns, with USB input collapse protection. */
	battery_smb5_update(battery_fg_bus.usbin, usbin_write, SMB5_USBIN_AICL_OPTIONS_CFG, 0x9c, 0x94, &problem);
	battery_smb5_update(battery_fg_bus.misc, misc_write, SMB5_MISC_AICL_RERUN_TIME_CFG, 0x03, 0x01, &problem);

	value = (uint8_t)(fcc_ua / SMB5_CURRENT_STEP_UA);
	battery_smb5_update(battery_fg_bus.chgr, chgr_write, SMB5_CHGR_FAST_CHARGE_CURRENT_CFG, 0xff, value, &problem);
	value = (uint8_t)(usb_icl_ua / SMB5_CURRENT_STEP_UA);
	battery_smb5_update(battery_fg_bus.usbin, usbin_write, SMB5_USBIN_CURRENT_LIMIT_CFG, 0xff, value, &problem);
	if (problem != NULL) {
		darwin_say("battery-chg: PM8150B configuration failed: %s\n", problem);
		return;
	}

	battery_smb5_usbin = battery_fg_bus.usbin;
	battery_smb5_usbin_write = usbin_write;
	battery_smb5_ready = true;
	darwin_say("battery-chg: PM8150B SMB5 configured, USB input limit %u uA, fast-charge limit %u uA, AICL on\n",
	    usb_icl_ua, fcc_ua);
}

static bool
battery_smb5_set_usb_limit(uint32_t ua)
{
	const char *problem = NULL;
	uint8_t value;

	if (!battery_smb5_ready || !battery_smb5_usbin || !battery_smb5_usbin_write) {
		return false;
	}
	if (ua < SMB5_USB_ICL_MIN_UA || ua > SMB5_USB_ICL_MAX_UA) {
		return false;
	}
	value = (uint8_t)(ua / SMB5_CURRENT_STEP_UA);
	battery_smb5_update(battery_smb5_usbin, battery_smb5_usbin_write, SMB5_USBIN_CURRENT_LIMIT_CFG,
	    0xff, value, &problem);
	if (problem != NULL) {
		darwin_say("battery-chg: could not set USB input limit %u uA: %s\n", ua, problem);
		return false;
	}
	return true;
}

/*
 * PM8150B USB Power Delivery sink.  The Type-C block (SPMI peripheral 0x15)
 * reports attach and Rp current; the PD PHY (peripheral 0x17) carries PD
 * messages.  This is deliberately a small fixed-PDO engine: it requests only
 * voltages in M1971's device-tree sink capabilities (5 V, 8 V, 9 V, and
 * 12 V), never PPS, AVS, or EPR.  A failed exchange leaves VBUS at 5 V.
 */
#define PDPHY_MSG_CONFIG_REG               0x40
#define PDPHY_CFG_DATA_ROLE                (1u << 3)
#define PDPHY_CFG_POWER_ROLE               (1u << 2)
#define PDPHY_CFG_REV_MASK                 0x03u
#define PDPHY_TX_SIZE_REG                  0x42
#define PDPHY_TX_CONTROL_REG               0x44
#define PDPHY_ENABLE_REG                   0x46
#define PDPHY_RX_SIZE_REG                  0x48
#define PDPHY_RX_STATUS_REG                0x4a
#define PDPHY_RX_ACK_REG                   0x4b
#define PDPHY_FRAME_FILTER_REG             0x4c
#define PDPHY_TX_HEADER_REG                0x60
#define PDPHY_TX_DATA_REG                  0x62
#define PDPHY_RX_BUFFER_REG                0x80
#define PDPHY_FILTER_SOP_AND_HARD_RESET    0x21
#define PDPHY_TX_SEND_MSG                  0x01
#define PDPHY_TX_SEND_SIGNAL               0x02
#define PDPHY_TX_RETRY_PD2                 (3u << 5)
#define PDPHY_TX_FRAME_HARD_RESET          (1u << 2)
#define PDPHY_PD_REV20                     1u

#define PM_TYPEC_SNK_STATUS_REG            0x06
#define PM_TYPEC_MISC_STATUS_REG           0x0b
#define PM_TYPEC_VBUS_DETECT               (1u << 5)
#define PM_TYPEC_SNK_SRC_MODE              (1u << 6)
#define PM_TYPEC_ATTACHED                  (1u << 0)
#define PM_TYPEC_SNK_RP_3A                 (1u << 1)
#define PM_TYPEC_SNK_RP_1P5A               (1u << 2)
#define PM_TYPEC_SNK_RP_DEFAULT            (1u << 3)
#define SMB5_USBIN_APSD_STATUS             0x07
#define SMB5_USBIN_APSD_RESULT             0x08
#define SMB5_USBIN_OPTIONS_1_CFG           0x62

#define PD_CTRL_GOOD_CRC                   1u
#define PD_CTRL_ACCEPT                     3u
#define PD_CTRL_REJECT                     4u
#define PD_CTRL_PS_RDY                     6u
#define PD_CTRL_GET_SOURCE_CAP             7u
#define PD_CTRL_WAIT                       12u
#define PD_CTRL_SOFT_RESET                 13u
#define PD_DATA_SOURCE_CAP                 1u
#define PD_DATA_REQUEST                    2u
#define PD_MAX_DATA_OBJECTS                7u

struct battery_pd_message {
	uint16_t header;
	uint32_t data[PD_MAX_DATA_OBJECTS];
};

enum battery_pd_state {
	PD_DETACHED,
	PD_WAIT_CAPS,
	PD_WAIT_ACCEPT,
	PD_WAIT_PS_RDY,
	PD_READY,
	PD_FAILED,
};

struct battery_pd_link {
	vm_offset_t tc, phy, phy_write;
	uint32_t tc_channel, phy_channel;
	enum battery_pd_state state;
	uint8_t tx_id;
	uint8_t caps[PD_MAX_DATA_OBJECTS][4];
	unsigned ncaps;
	uint32_t rejected;
	unsigned selected;
	unsigned selected_mv, selected_ma;
	unsigned cc_ma;
	uint8_t tc_misc, tc_snk;
	uint8_t apsd_status, apsd_result, usbin_options;
};

static struct battery_pd_link battery_pd;
static struct darwin_vreg battery_pd_l2 = { .name = "ldoa2", .kind = CMD_DB_VRM };
static vm_offset_t battery_pd_rsc;

#define BATTERY_PD_L2_MV       3072u
#define BATTERY_PD_RSC_SIZE    0x10000UL

static bool
battery_pd_power_on(void)
{
	const struct darwin_vreg_range ldo_range = VREG_PMIC5_PLDO;
	const struct cmd_db_header *db;
	struct darwin_vreg_request request = { 0 };
	const char *problem;

	if (darwin_board()->rpmh.cmd_db == 0 || darwin_board()->rpmh.cmd_db_size == 0 ||
	    darwin_board()->rpmh.rsc == 0) {
		darwin_say("battery-pd: no RPMh command database or sequencer for vdd-pdphy\n");
		return false;
	}
	db = (const struct cmd_db_header *)ml_io_map_wcomb(darwin_board()->rpmh.cmd_db,
	    darwin_board()->rpmh.cmd_db_size);
	if (db == NULL || !darwin_cmd_db_valid(db) ||
	    !darwin_vreg_find(&battery_pd_l2, db, darwin_board()->rpmh.cmd_db_size, "ldoa2", CMD_DB_VRM)) {
		darwin_say("battery-pd: PM8150 L2 (ldoa2) is absent from the RPMh command database\n");
		return false;
	}
	battery_pd_rsc = ml_io_map(darwin_board()->rpmh.rsc, BATTERY_PD_RSC_SIZE);
	if (battery_pd_rsc == 0) {
		darwin_say("battery-pd: the RPMh command sequencer could not be mapped\n");
		return false;
	}
	if (!darwin_vreg_on(&request, &battery_pd_l2, BATTERY_PD_L2_MV, PMIC5_LDO_MODE_HPM, &ldo_range)) {
		return false;
	}
	darwin_rpmh_lock();
	problem = darwin_vreg_send(battery_pd_rsc, darwin_board()->rpmh.tcs_offset, &request);
	darwin_rpmh_unlock();
	if (problem != NULL) {
		darwin_say("battery-pd: PM8150 L2 request: %s\n", problem);
	}
	if (!battery_pd_l2.voted) {
		return false;
	}
	delay_for_interval(5, NSEC_PER_MSEC);
	darwin_say("battery-pd: PM8150 L2 (vdd-pdphy) enabled at %u mV in HPM\n", BATTERY_PD_L2_MV);
	return true;
}

static uint16_t
battery_pd_le16(const uint8_t *p)
{
	return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}

static uint32_t
battery_pd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool
battery_pd_read(vm_offset_t observer, uint8_t reg, void *buffer, uint32_t count)
{
	uint8_t *bytes = buffer;

	if (!observer) {
		return false;
	}
	while (count != 0) {
		uint32_t n = count > 8 ? 8 : count;
		const char *problem;

		darwin_spmi_lock();
		problem = darwin_spmi_read(observer, reg, bytes, n);
		darwin_spmi_unlock();
		if (problem != NULL) {
			return false;
		}
		bytes += n;
		reg += (uint8_t)n;
		count -= n;
	}
	return true;
}

static bool
battery_pd_write(vm_offset_t writer, uint8_t reg, uint8_t value)
{
	const char *problem;

	if (!writer) {
		return false;
	}
	darwin_spmi_lock();
	problem = darwin_spmi_write(writer, reg, value);
	darwin_spmi_unlock();
	return problem == NULL;
}

static bool
battery_pd_write_bytes(vm_offset_t writer, uint8_t reg, const void *buffer, uint32_t count)
{
	const uint8_t *bytes = buffer;

	if (!writer) {
		return false;
	}
	while (count != 0) {
		uint32_t n = count > 8 ? 8 : count;
		const char *problem;

		darwin_spmi_lock();
		problem = darwin_spmi_write_bytes(writer, reg, bytes, n);
		darwin_spmi_unlock();
		if (problem != NULL) {
			return false;
		}
		bytes += n;
		reg += (uint8_t)n;
		count -= n;
	}
	return true;
}

static bool
battery_pd_update(vm_offset_t observer, vm_offset_t writer, uint8_t reg, uint8_t mask, uint8_t value)
{
	uint8_t old;
	const char *problem;
	bool ok = false;

	if (!observer || !writer) {
		return false;
	}
	darwin_spmi_lock();
	problem = darwin_spmi_read(observer, reg, &old, 1);
	if (problem == NULL) {
		problem = darwin_spmi_write(writer, reg, (uint8_t)((old & (uint8_t)~mask) | (value & mask)));
		ok = problem == NULL;
	}
	darwin_spmi_unlock();
	return ok;
}

static bool
battery_pd_port_attached(unsigned *cc_ma)
{
	uint8_t misc, snk;

	if (!battery_pd_read(battery_pd.tc, PM_TYPEC_MISC_STATUS_REG, &misc, 1) ||
	    !battery_pd_read(battery_pd.tc, PM_TYPEC_SNK_STATUS_REG, &snk, 1)) {
		return false;
	}
	battery_pd.tc_misc = misc;
	battery_pd.tc_snk = snk;
	(void)battery_pd_read(battery_fg_bus.usbin, SMB5_USBIN_APSD_STATUS, &battery_pd.apsd_status, 1);
	(void)battery_pd_read(battery_fg_bus.usbin, SMB5_USBIN_APSD_RESULT, &battery_pd.apsd_result, 1);
	(void)battery_pd_read(battery_fg_bus.usbin, SMB5_USBIN_OPTIONS_1_CFG, &battery_pd.usbin_options, 1);
	if (!(misc & PM_TYPEC_ATTACHED) || !(misc & PM_TYPEC_VBUS_DETECT) || (misc & PM_TYPEC_SNK_SRC_MODE)) {
		return false;
	}
	*cc_ma = (snk & PM_TYPEC_SNK_RP_3A) ? 3000 :
	    (snk & PM_TYPEC_SNK_RP_1P5A) ? 1500 :
	    (snk & PM_TYPEC_SNK_RP_DEFAULT) ? 500 : 500;
	return true;
}

static bool
battery_pd_enable(void)
{
	uint8_t config = 0, enable = 0, filter = 0, ack = 0;

	/* Protocol revision 2.0, power sink, data device. */
	if (!battery_pd_update(battery_pd.phy, battery_pd.phy_write, PDPHY_MSG_CONFIG_REG, 0x0f, PDPHY_PD_REV20) ||
	    !battery_pd_write(battery_pd.phy_write, PDPHY_ENABLE_REG, 0) ||
	    !battery_pd_write(battery_pd.phy_write, PDPHY_ENABLE_REG, 1) ||
	    !battery_pd_write(battery_pd.phy_write, PDPHY_FRAME_FILTER_REG, PDPHY_FILTER_SOP_AND_HARD_RESET) ||
	    !battery_pd_write(battery_pd.phy_write, PDPHY_RX_ACK_REG, 0)) {
		return false;
	}
	delay(1000);
	(void)battery_pd_read(battery_pd.phy, PDPHY_MSG_CONFIG_REG, &config, 1);
	(void)battery_pd_read(battery_pd.phy, PDPHY_ENABLE_REG, &enable, 1);
	(void)battery_pd_read(battery_pd.phy, PDPHY_FRAME_FILTER_REG, &filter, 1);
	(void)battery_pd_read(battery_pd.phy, PDPHY_RX_ACK_REG, &ack, 1);
	darwin_say("battery-pd: PD PHY config=%#x enable=%#x filter=%#x rx_ack=%#x\n",
	    config, enable, filter, ack);
	return true;
}

static void
battery_pd_disable(void)
{
	(void)battery_pd_write(battery_pd.phy_write, PDPHY_TX_CONTROL_REG, 0);
	(void)battery_pd_write(battery_pd.phy_write, PDPHY_FRAME_FILTER_REG, 0);
	(void)battery_pd_write(battery_pd.phy_write, PDPHY_ENABLE_REG, 0);
}

static bool
battery_pd_transmit(uint16_t header, const uint32_t *data)
{
	uint8_t bytes[2 + PD_MAX_DATA_OBJECTS * 4];
	uint32_t count = (header >> 12) & 7u;
	uint32_t total = 2 + count * 4;

	if (count > PD_MAX_DATA_OBJECTS) {
		return false;
	}
	bytes[0] = (uint8_t)header;
	bytes[1] = (uint8_t)(header >> 8);
	for (uint32_t i = 0; i < count; i++) {
		bytes[2 + i * 4] = (uint8_t)data[i];
		bytes[3 + i * 4] = (uint8_t)(data[i] >> 8);
		bytes[4 + i * 4] = (uint8_t)(data[i] >> 16);
		bytes[5 + i * 4] = (uint8_t)(data[i] >> 24);
	}
	if (!battery_pd_write(battery_pd.phy_write, PDPHY_TX_CONTROL_REG, 0) ||
	    !battery_pd_write_bytes(battery_pd.phy_write, PDPHY_TX_HEADER_REG, bytes, 2) ||
	    (count != 0 &&
	    !battery_pd_write_bytes(battery_pd.phy_write, PDPHY_TX_DATA_REG, bytes + 2, count * 4)) ||
	    !battery_pd_write(battery_pd.phy_write, PDPHY_TX_SIZE_REG, (uint8_t)(total - 1)) ||
	    !battery_pd_write(battery_pd.phy_write, PDPHY_TX_CONTROL_REG, PDPHY_TX_SEND_MSG | PDPHY_TX_RETRY_PD2)) {
		return false;
	}
	return true;
}

static uint16_t
battery_pd_header(unsigned type, unsigned objects)
{
	return (uint16_t)((type & 0x1f) | PDPHY_PD_REV20 << 6 |
	    ((uint16_t)(battery_pd.tx_id++ & 7) << 9) | ((objects & 7u) << 12));
}

static bool
battery_pd_send_control(unsigned type)
{
	uint16_t header = battery_pd_header(type, 0);

	return battery_pd_transmit(header, NULL);
}

static bool
battery_pd_send_get_source_cap(void)
{
	return battery_pd_send_control(PD_CTRL_GET_SOURCE_CAP);
}

static bool
battery_pd_send_request(void)
{
	uint32_t current = battery_pd.selected_ma / 10;
	uint32_t rdo = ((battery_pd.selected + 1) & 7u) << 28 | (1u << 25) | (1u << 24) |
	    (current & 0x3ffu) << 10 | (current & 0x3ffu);
	uint16_t header = battery_pd_header(PD_DATA_REQUEST, 1);

	return battery_pd_transmit(header, &rdo);
}

static bool
battery_pd_hard_reset(void)
{
	return battery_pd_write(battery_pd.phy_write, PDPHY_TX_CONTROL_REG, 0) &&
	    battery_pd_write(battery_pd.phy_write, PDPHY_TX_CONTROL_REG,
	    PDPHY_TX_SEND_SIGNAL | PDPHY_TX_RETRY_PD2 | PDPHY_TX_FRAME_HARD_RESET);
}

static bool
battery_pd_receive(struct battery_pd_message *message)
{
	uint8_t ack, raw, rx_status, bytes[2 + PD_MAX_DATA_OBJECTS * 4];
	uint32_t count, length;

	if (!battery_pd_read(battery_pd.phy, PDPHY_RX_ACK_REG, &ack, 1) || !(ack & 1)) {
		return false;
	}
	if (!battery_pd_read(battery_pd.phy, PDPHY_RX_SIZE_REG, &raw, 1) || raw == 0 || raw > 2 + PD_MAX_DATA_OBJECTS * 4 - 1) {
		(void)battery_pd_write(battery_pd.phy_write, PDPHY_RX_ACK_REG, 0);
		return false;
	}
	length = (uint32_t)raw + 1;
	(void)battery_pd_read(battery_pd.phy, PDPHY_RX_STATUS_REG, &rx_status, 1);
	if (!battery_pd_read(battery_pd.phy, PDPHY_RX_BUFFER_REG, bytes, length)) {
		(void)battery_pd_write(battery_pd.phy_write, PDPHY_RX_ACK_REG, 0);
		return false;
	}
	(void)battery_pd_write(battery_pd.phy_write, PDPHY_RX_ACK_REG, 0);
	message->header = battery_pd_le16(bytes);
	count = (message->header >> 12) & 7u;
	if (length < 2 + count * 4) {
		return false;
	}
	for (uint32_t i = 0; i < count; i++) {
		message->data[i] = battery_pd_le32(bytes + 2 + i * 4);
	}
	return true;
}

static bool
battery_pd_choose(void)
{
	static const struct {
		unsigned mv, ma;
	} sink_caps[] = {
		{ 5000, 3000 }, { 8000, 3000 }, { 9000, 3000 }, { 12000, 2250 },
	};
	unsigned best = PD_MAX_DATA_OBJECTS, best_mv = 0, best_ma = 0;
	uint32_t best_power = 0;

	for (unsigned i = 0; i < battery_pd.ncaps; i++) {
		uint32_t pdo = battery_pd_le32(battery_pd.caps[i]);
		unsigned mv, pdo_ma;

		if ((pdo >> 30) != 0 || (battery_pd.rejected & (1u << i))) {
			continue;
		}
		mv = ((pdo >> 10) & 0x3ffu) * 50u;
		pdo_ma = (pdo & 0x3ffu) * 10u;
		for (unsigned j = 0; j < sizeof(sink_caps) / sizeof(sink_caps[0]); j++) {
			unsigned ma, power;

			if (mv != sink_caps[j].mv || pdo_ma < 500) {
				continue;
			}
			ma = pdo_ma;
			if (ma > sink_caps[j].ma) {
				ma = sink_caps[j].ma;
			}
			if (ma > battery_pd.cc_ma) {
				ma = battery_pd.cc_ma;
			}
			power = mv * ma;
			if (power > best_power || (power == best_power && mv < best_mv)) {
				best = i;
				best_mv = mv;
				best_ma = ma;
				best_power = power;
			}
		}
	}
	if (best == PD_MAX_DATA_OBJECTS) {
		return false;
	}
	battery_pd.selected = best;
	battery_pd.selected_mv = best_mv;
	battery_pd.selected_ma = best_ma;
	return true;
}

static bool
battery_pd_handle_caps(struct battery_pd_message *message)
{
	uint32_t count = (message->header >> 12) & 7u;

	if (count == 0 || count > PD_MAX_DATA_OBJECTS) {
		return false;
	}
	battery_pd.ncaps = count;
	battery_pd.rejected = 0;
	for (uint32_t i = 0; i < count; i++) {
		uint32_t pdo = message->data[i];
		battery_pd.caps[i][0] = (uint8_t)pdo;
		battery_pd.caps[i][1] = (uint8_t)(pdo >> 8);
		battery_pd.caps[i][2] = (uint8_t)(pdo >> 16);
		battery_pd.caps[i][3] = (uint8_t)(pdo >> 24);
	}
	if (!battery_pd_choose()) {
		darwin_say("battery-pd: source offered no usable fixed PDO (only 5/8/9/12 V are accepted)\n");
		return false;
	}
	if (!battery_pd_send_request()) {
		darwin_say("battery-pd: could not transmit Request for PDO %u\n", battery_pd.selected + 1);
		return false;
	}
	battery_pd.state = PD_WAIT_ACCEPT;
	darwin_say("battery-pd: requested PDO %u, %u mV at %u mA\n", battery_pd.selected + 1,
	    battery_pd.selected_mv, battery_pd.selected_ma);
	return true;
}

static bool
battery_pd_contract_ready(void)
{
	if (!battery_smb5_set_usb_limit(battery_pd.selected_ma * 1000)) {
		darwin_say("battery-pd: could not apply %u mA input limit, returning to 5 V\n", battery_pd.selected_ma);
		(void)battery_pd_hard_reset();
		battery_pd.state = PD_FAILED;
		return false;
	}
	battery_pd.state = PD_READY;
	darwin_say("battery-pd: contract ready, %u mV at %u mA; PM8150B input limit %u mA\n",
	    battery_pd.selected_mv, battery_pd.selected_ma, battery_pd.selected_ma);
	return true;
}

static void
battery_pd_handle_message(struct battery_pd_message *message)
{
	unsigned type = message->header & 0x1f;
	unsigned objects = (message->header >> 12) & 7;

	darwin_say("battery-pd: RX header=%#x type=%u objects=%u\n", message->header, type, objects);
	if (objects != 0) {
		if (type == PD_DATA_SOURCE_CAP) {
			(void)battery_pd_handle_caps(message);
		}
		return;
	}
	switch (type) {
	case PD_CTRL_GOOD_CRC:
		break;
	case PD_CTRL_ACCEPT:
		if (battery_pd.state == PD_WAIT_ACCEPT) {
			battery_pd.state = PD_WAIT_PS_RDY;
		}
		break;
	case PD_CTRL_PS_RDY:
		if (battery_pd.state == PD_WAIT_PS_RDY) {
			(void)battery_pd_contract_ready();
		}
		break;
	case PD_CTRL_REJECT:
		if (battery_pd.state == PD_WAIT_ACCEPT) {
			battery_pd.rejected |= 1u << battery_pd.selected;
			if (battery_pd_choose() && battery_pd_send_request()) {
				battery_pd.state = PD_WAIT_ACCEPT;
				darwin_say("battery-pd: source rejected PDO; requested PDO %u, %u mV at %u mA\n",
				    battery_pd.selected + 1, battery_pd.selected_mv, battery_pd.selected_ma);
			} else {
				battery_pd.state = PD_FAILED;
			}
		}
		break;
	case PD_CTRL_WAIT:
		if (battery_pd.state == PD_WAIT_ACCEPT) {
			battery_pd.state = PD_WAIT_ACCEPT;
		}
		break;
	case PD_CTRL_SOFT_RESET:
		(void)battery_pd_send_control(PD_CTRL_ACCEPT);
		battery_pd.state = PD_FAILED;
		break;
	default:
		break;
	}
}

static void
battery_pd_say_rx_state(const char *when)
{
	uint8_t ack = 0, size = 0, status = 0;

	(void)battery_pd_read(battery_pd.phy, PDPHY_RX_ACK_REG, &ack, 1);
	(void)battery_pd_read(battery_pd.phy, PDPHY_RX_SIZE_REG, &size, 1);
	(void)battery_pd_read(battery_pd.phy, PDPHY_RX_STATUS_REG, &status, 1);
	darwin_say("battery-pd: %s, rx_ack=%#x rx_size=%#x rx_status=%#x\n", when, ack, size, status);
}

static void
battery_pd_thread(void *parameter, __unused wait_result_t result)
{
	unsigned missing = 0, wait_ticks = 0, failed_ticks = 0, hard_resets = 0;

	(void)parameter;
	for (;;) {
		unsigned cc_ma;
		bool attached = battery_pd_port_attached(&cc_ma);
		enum battery_pd_state state_before_messages;
		bool ask_source_cap = false;

		if (!attached) {
			if (++missing == 20 && battery_pd.state != PD_DETACHED) {
				battery_pd_disable();
				battery_pd.state = PD_DETACHED;
				wait_ticks = failed_ticks = hard_resets = 0;
				darwin_say("battery-pd: source detached; PD PHY disabled\n");
			}
			delay_for_interval(10, NSEC_PER_MSEC);
			continue;
		}
		missing = 0;
		battery_pd.cc_ma = cc_ma;
		if (battery_pd.state == PD_DETACHED) {
			if (!battery_pd_enable()) {
				battery_pd.state = PD_FAILED;
				darwin_say("battery-pd: PM8150B PD PHY could not be enabled\n");
			} else {
				battery_pd.tx_id = 0;
				battery_pd.state = PD_WAIT_CAPS;
				wait_ticks = failed_ticks = hard_resets = 0;
				ask_source_cap = true;
				darwin_say("battery-pd: sink enabled, Type-C misc=%#x snk=%#x Rp limit %u mA; APSD status=%#x result=%#x options=%#x\n",
				    battery_pd.tc_misc, battery_pd.tc_snk, cc_ma, battery_pd.apsd_status,
				    battery_pd.apsd_result, battery_pd.usbin_options);
			}
		}
		if (battery_pd.state == PD_FAILED) {
			if (++failed_ticks >= 300) {
				battery_pd_disable();
				battery_pd.state = PD_DETACHED;
			}
			delay_for_interval(10, NSEC_PER_MSEC);
			continue;
		}

		state_before_messages = battery_pd.state;
		for (unsigned i = 0; i < 8; i++) {
			struct battery_pd_message message = { 0 };

			if (!battery_pd_receive(&message)) {
				break;
			}
			battery_pd_handle_message(&message);
		}
		if (ask_source_cap && battery_pd.state == PD_WAIT_CAPS) {
			if (!battery_pd_send_get_source_cap()) {
				battery_pd.state = PD_FAILED;
				darwin_say("battery-pd: could not send Get_Source_Cap\n");
			} else {
				darwin_say("battery-pd: asked the source for its capabilities\n");
			}
		}
		if (battery_pd.state != state_before_messages) {
			wait_ticks = 0;
		}
		if (battery_pd.state == PD_WAIT_CAPS || battery_pd.state == PD_WAIT_ACCEPT ||
		    battery_pd.state == PD_WAIT_PS_RDY) {
			wait_ticks++;
		} else {
			wait_ticks = 0;
		}
		if (battery_pd.state == PD_WAIT_CAPS && wait_ticks >= 200) {
			battery_pd_say_rx_state("no Source_Capabilities after 2 seconds");
			if (hard_resets++ == 0 && battery_pd_hard_reset()) {
				wait_ticks = 0;
				battery_pd.tx_id = 0;
				darwin_say("battery-pd: sent Hard Reset\n");
			} else {
				battery_pd.state = PD_FAILED;
				darwin_say("battery-pd: no Source_Capabilities; keeping 5 V\n");
			}
		} else if (battery_pd.state == PD_WAIT_ACCEPT && wait_ticks >= 200) {
			battery_pd.state = PD_FAILED;
			darwin_say("battery-pd: source did not Accept the request; keeping 5 V\n");
		} else if (battery_pd.state == PD_WAIT_PS_RDY && wait_ticks >= 200) {
			battery_pd.state = PD_FAILED;
			darwin_say("battery-pd: source sent no PS_RDY; keeping 5 V\n");
		}
		delay_for_interval(battery_pd.state == PD_READY ? 50 : 10, NSEC_PER_MSEC);
	}
}

static void
battery_usb_pd_init(const struct darwin_spmi *arb)
{
	uint32_t enabled = 0;
	thread_t thread;

	PE_parse_boot_argn("usb_pd", &enabled, sizeof(enabled));
	if (!enabled) {
		return;
	}
	if (!battery_smb5_ready) {
		darwin_say("battery-pd: usb_pd=1 requires a configured PM8150B charger (battery_chg=1)\n");
		return;
	}
	if (!battery_fg_bus.tc || !battery_fg_bus.pdphy ||
	    battery_fg_bus.tc_channel == UINT32_MAX || battery_fg_bus.pdphy_channel == UINT32_MAX) {
		darwin_say("battery-pd: PM8150B Type-C (0x15) or PD PHY (0x17) is missing\n");
		return;
	}
	if (darwin_spmi_channel_owner(arb, battery_fg_bus.tc_channel) != arb->system ||
	    darwin_spmi_channel_owner(arb, battery_fg_bus.pdphy_channel) != arb->system) {
		darwin_say("battery-pd: the PM8150B Type-C/PD channels are not owned by this execution environment\n");
		return;
	}
	if (!battery_pd_power_on()) {
		darwin_say("battery-pd: vdd-pdphy could not be powered; keeping 5 V\n");
		return;
	}
	battery_pd.tc = battery_fg_bus.tc;
	battery_pd.tc_channel = battery_fg_bus.tc_channel;
	battery_pd.phy = battery_fg_bus.pdphy;
	battery_pd.phy_channel = battery_fg_bus.pdphy_channel;
	battery_pd.phy_write = darwin_spmi_map_write(arb, battery_pd.phy_channel);
	battery_pd.state = PD_DETACHED;
	if (!battery_pd.phy_write) {
		darwin_say("battery-pd: the PM8150B PD PHY SPMI write channel could not be mapped\n");
		return;
	}
	if (kernel_thread_start(battery_pd_thread, NULL, &thread) != KERN_SUCCESS) {
		darwin_say("battery-pd: could not start the USB PD sink thread\n");
		return;
	}
	thread_deallocate(thread);
	darwin_say("battery-pd: PM8150B USB PD sink started\n");
}

static bool
battery_fg_sample(struct darwin_battery_state *state, int *soc, int *voltage_mv, int *current_ma,
	bool *battery_present, bool *usb_present, uint8_t *charger_state)
{
	uint8_t info[4], soc_status, soc_bytes[2], chgr, batif, usbin;
	uint16_t voltage_raw, soc_raw;
	int16_t current_raw;

	if (!battery_fg_read(battery_fg_bus.batt_info, 0xa0, info, sizeof(info)) ||
	    !battery_fg_read(battery_fg_bus.batt_soc, 0x06, &soc_status, 1) ||
	    !battery_fg_read(battery_fg_bus.batt_soc, 0x09, soc_bytes, sizeof(soc_bytes)) ||
	    !battery_fg_read(battery_fg_bus.chgr, 0x06, &chgr, 1) ||
	    !battery_fg_read(battery_fg_bus.batif, 0x10, &batif, 1) ||
	    !battery_fg_read(battery_fg_bus.usbin, 0x10, &usbin, 1)) {
		return false;
	}
	voltage_raw = (uint16_t)info[0] | (uint16_t)info[1] << 8;
	current_raw = (int16_t)((uint16_t)info[2] | (uint16_t)info[3] << 8);
	soc_raw = (uint16_t)soc_bytes[0] | (uint16_t)soc_bytes[1] << 8;
	*voltage_mv = (int)((uint64_t)voltage_raw * 122070 / 1000000);
	*current_ma = (int)((int64_t)current_raw * 488281 / 1000000);
	*soc = (int)((uint32_t)soc_raw * 10000u / 0xffffu);
	*battery_present = !(batif & ((1u << 4) | (1u << 5)));
	*usb_present = (usbin & (1u << 4)) != 0;
	*charger_state = chgr & 7;
	(void)soc_status;
	return true;
}

static void
battery_fg_report(void)
{
	struct darwin_battery_state state = { 0 };
	int soc, voltage_mv, current_ma;
	bool present, usb;
	uint8_t charger_state;

	if (!battery_fg_active) {
		return;
	}
	if (!battery_fg_sample(&state, &soc, &voltage_mv, &current_ma, &present, &usb, &charger_state)) {
		battery_fg_failures++;
		return;
	}
	state.size = sizeof(state);
	state.percent_hundredths = soc;
	state.voltage_uv = voltage_mv * 1000;
	state.current_ua = -current_ma * 1000;
	state.temperature_hundredths = -27300;
	state.present = present;
	state.external = usb;
	if (!usb) {
		state.status = 2;
	} else if (charger_state == 1 || charger_state == 2 || charger_state == 3 || charger_state == 4) {
		state.status = 1;
	} else if (charger_state == 0 || charger_state == 5) {
		state.status = 4;
	} else {
		state.status = 3;
	}
	DarwinBatteryReport(&state, sizeof(state));
	/* DarwinBatteryReport is shared with the DSP path and marks that source internally. */
	battery_source_dsp = 0;
	battery_fg_reads++;
	darwin_say("battery-fg: SOC=%d%% V=%d mV I=%d mA battery=%u usb=%u charger_state=%u (%llu reads, %llu failed)\n",
	    soc / 100, voltage_mv, current_ma, present, usb, charger_state, battery_fg_reads, battery_fg_failures);
}

static void
battery_fg_thread(void *parameter, __unused wait_result_t result)
{
	(void)parameter;
	for (;;) {
		battery_fg_report();
		delay_for_interval(5000, NSEC_PER_MSEC);
	}
}

void
darwin_battery_report(const struct darwin_battery_state *b)
{
	int percent = (b->percent_hundredths + 50) / 100;
	const int hundredths = b->temperature_hundredths;
	struct darwin_battery_state told = *b;  /* what is handed on: the DSP's, and how long the charge lasts */
	bool back;

	/* (under the lock, as the loader's readings: see battery_report_lock) */
	lck_mtx_lock(&battery_report_lock);
	battery_soc_percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
	battery_voltage_mv = b->voltage_uv / 1000;
	battery_current_ma = b->current_ua / 1000;
	/*
	 * (looked at before it is rounded: near the int's end, adding to it went past. Rounded half away from 0: C's division
	 * goes toward 0, and + 50 made -1.00 C 0 C, -40.00 C -39 C)
	 */
	battery_temperature_c = hundredths >= BATTERY_COLDEST_C * 100 && hundredths <= BATTERY_HOTTEST_C * 100 ?
	    battery_plausible_c((hundredths + (hundredths < 0 ? -50 : 50)) / 100) : -273;
	battery_present = b->present != 0;
	battery_charger_present = b->external != 0;
	battery_charging = b->status == 1;      /* POWER_SUPPLY_STATUS_CHARGING */
	battery_soc_estimated = 0;
	battery_charger_action = b->status;
	if (b->full_uah > 0) {
		battery_full_uah = b->full_uah;
	}
	if (b->design_uah > 0) {
		battery_design_uah = b->design_uah;
	}
	if (b->cycles > 0) {
		battery_cycles = b->cycles;
	}
	back = !battery_source_dsp && battery_dsp_gave_way;
	battery_dsp_gave_way = false;
	battery_source_dsp = 1;
	__atomic_store_n(&battery_fresh_at, mach_absolute_time(), __ATOMIC_RELAXED);
	__atomic_store_n(&battery_heard, true, __ATOMIC_RELAXED);
	battery_updates++;
	battery_time_tell(&told);
	DarwinBatteryReport(&told, sizeof(told));
	lck_mtx_unlock(&battery_report_lock);
	if (back) {
		printf("battery: the audio DSP's battery manager speaks again: its readings are passed on again\n");
	}
	(void)battery_quiet();          /* (that it speaks again, if it had gone quiet) */
}

/*
 * The audio DSP's battery manager is gone for good in this run (the DSP has said it gave up: adsp.c). Its last report
 * said what the port and the battery were then -- a charger on, charging -- and with no other source (the loader's
 * cache is not valid where the firmware has no charger protocols) iOS went on showing that: the bolt with the cable
 * out. From here the charge stays at its last figure, and nothing is said to be on the port or going into the battery:
 * not known is shown as not there, not as the last thing heard.
 */
void
darwin_battery_source_lost(const char *why)
{
	struct darwin_battery_state told;

	lck_mtx_lock(&battery_report_lock);
	if (!battery_source_dsp) {
		lck_mtx_unlock(&battery_report_lock);
		return;
	}
	memset(&told, 0, sizeof(told));
	told.size = sizeof(told);
	told.percent_hundredths = battery_soc_percent * 100;
	told.voltage_uv = battery_voltage_mv * 1000;
	told.temperature_hundredths = battery_temperature_c > -273 ? battery_temperature_c * 100 : 2500;
	told.present = battery_present;
	told.external = 0;
	told.status = 3;                        /* POWER_SUPPLY_STATUS_NOT_CHARGING */
	told.full_uah = battery_full_uah;
	told.design_uah = battery_design_uah;
	told.cycles = battery_cycles;
	battery_charger_present = 0;
	battery_charging = 0;
	battery_current_ma = 0;
	battery_charger_action = 3;
	battery_time_tell(&told);
	DarwinBatteryReport(&told, sizeof(told));
	lck_mtx_unlock(&battery_report_lock);
	printf("battery: %s: its last charge (%d%%) is kept, the port and the charging are no longer said to be as it last said\n",
	    why, battery_soc_percent);
}

static void
battery_thread(__unused void *parameter, __unused wait_result_t result)
{
	for (unsigned tick = 0;; tick++) {
		battery_poll();
		(void)battery_quiet();  /* (said here too: nothing else may ask) */
		if (tick % 12 == 0) {
			printf("battery: SOC=%d%%%s, V=%d mV, I=%d mA, T=%d C, battery=%d charger=%d charging=%d "
			    "action=%d (%llu reads, %llu failed)\n", battery_soc_percent,
			    battery_soc_estimated ? " (voltage estimate)" : "", battery_voltage_mv,
			    battery_current_ma, battery_temperature_c, battery_present, battery_charger_present,
			    battery_charging, battery_charger_action, battery_updates, battery_failures);
		}
		delay_for_interval(5000, NSEC_PER_MSEC);
	}
}

void
darwin_battery_init(void)
{
	uint32_t enabled = 0;
	uint64_t shared_pa = 0;
	vm_offset_t page;
	thread_t thread;

	if (!darwin_board_has(DARWIN_HAS_BATTERY_UEFI)) return;
	if (!PE_parse_boot_argn("battery", &enabled, sizeof(enabled)) || !enabled) return;
	PE_parse_boot_argn("battery_shown", &battery_shown_override, sizeof(battery_shown_override));
	/* battery_shared_pa=ADDRESS: the page the loader shares the charger's state in (the loader gives it) */
	if (!PE_parse_boot_argn("battery_shared_pa", &shared_pa, sizeof(shared_pa)) || shared_pa == 0) {
		printf("battery: xnuloader did not provide battery_shared_pa\n");
		return;
	}
	page = ml_io_map((vm_offset_t)(shared_pa & ~(LOADER_PAGE_SIZE - 1)), LOADER_PAGE_SIZE);
	shared_battery = (volatile struct loader_battery *)(page + (shared_pa & (LOADER_PAGE_SIZE - 1)));
	if (shared_battery->magic != LOADER_BATTERY_MAGIC || shared_battery->version != LOADER_BATTERY_VERSION ||
	    shared_battery->size < sizeof(struct loader_battery)) {
		printf("battery: bad xnuloader cache at %#llx (magic %#llx version %u size %u)\n", shared_pa,
		    shared_battery->magic, shared_battery->version, shared_battery->size);
		return;
	}
	printf("battery: Qualcomm UEFI cache at pa %#llx; polling every 5 seconds\n", shared_pa);
	if (kernel_thread_start(battery_thread, NULL, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}

/*
 * Read-only PM8150B fuel-gauge bring-up probe. M1971's qcom,fg-gen4 node is a
 * container whose child SRAM windows are not represented by a normal board
 * section yet. This probe maps the existing SPMI arbiter, identifies the FG
 * peripherals, and reads the BATT_INFO shadow registers without changing any
 * PMIC state. It is enabled only by battery_fg_probe=1.
 */
/* battery_fg=1: read-only PM8150B fuel-gauge reporting through SPMI. */
void
darwin_battery_fg_probe_init(void)
{
	uint32_t asked = 0;
	uint32_t active = 0;
	struct darwin_spmi arb = { 0 };
	unsigned found = 0;
	vm_offset_t chgr = 0, batif = 0, usbin = 0, misc = 0, tc = 0, pdphy = 0;
	vm_offset_t batt_soc = 0, batt_info = 0;
	uint32_t chgr_channel = UINT32_MAX, usbin_channel = UINT32_MAX, misc_channel = UINT32_MAX;
	uint32_t tc_channel = UINT32_MAX, pdphy_channel = UINT32_MAX;
	thread_t thread;

	PE_parse_boot_argn("battery_fg_probe", &asked, sizeof(asked));
	PE_parse_boot_argn("battery_fg", &active, sizeof(active));
	if (!asked && !active) {
		return;
	}
	if (!darwin_spmi_map(&arb)) {
		darwin_say("battery-fg: SPMI arbiter unavailable (version %#x)\n", arb.version);
		return;
	}
	darwin_say("battery-fg: scanning SPMI slave 2, %u channels\n", arb.channels);
	for (uint32_t n = 0; n < arb.channels; n++) {
		uint32_t map = darwin_spmi_channel_map(&arb, n);
		uint32_t ppid;
		uint8_t type[2] = { 0 }, info[4] = { 0 };
		vm_offset_t observer;
		const char *problem;

		/* SPMI_ID_OF is the board's PPID: slave in the high byte, peripheral in the low byte. */
		ppid = SPMI_ID_OF(map);
		if (map == 0 || (ppid >> 8) != 2) {
			continue;
		}
		observer = darwin_spmi_observer(&arb, n);
		if (ppid == 0x210) chgr = observer;
		if (ppid == 0x212) batif = observer;
		if (ppid == 0x213) usbin = observer;
		if (ppid == 0x216) misc = observer;
		if (ppid == 0x215) tc = observer;
		if (ppid == 0x217) pdphy = observer;
		if (ppid == 0x240) batt_soc = observer;
		if (ppid == 0x241) batt_info = observer;
		if (ppid == 0x210) chgr_channel = n;
		if (ppid == 0x213) usbin_channel = n;
		if (ppid == 0x216) misc_channel = n;
		if (ppid == 0x215) tc_channel = n;
		if (ppid == 0x217) pdphy_channel = n;
		darwin_spmi_lock();
		problem = darwin_spmi_read(observer, 0x04, type, 2);
		if (problem == NULL && (type[1] == 0x10 || type[1] == 0x11 || type[1] == 0x0d || type[1] == 0x13)) {
			problem = darwin_spmi_read(observer, 0xa0, info, sizeof(info));
		}
		darwin_spmi_unlock();
		if (problem != NULL) {
			darwin_say("battery-fg: channel %u peripheral %#x read failed: %s\n", n, map & 0xff, problem);
			continue;
		}
		if (asked > 1) {
			darwin_say("battery-fg: channel %u PPID %#x type %#x subtype %#x\n", n, ppid, type[0], type[1]);
		}
		if (type[1] == 0x10 || type[1] == 0x11 || type[1] == 0x0d || type[1] == 0x13) {
			int voltage_mv = 0, current_ma = 0;
			if (type[1] == 0x11) {
				uint16_t voltage_raw = (uint16_t)info[0] | (uint16_t)info[1] << 8;
				int16_t current_raw = (int16_t)((uint16_t)info[2] | (uint16_t)info[3] << 8);
				voltage_mv = (int)((uint64_t)voltage_raw * 122070 / 1000000);
				current_ma = (int)((int64_t)current_raw * 488281 / 1000000);
			}
			darwin_say("battery-fg: channel %u PPID %#x type %#x subtype %#x BATT_INFO a0..a3=%02x %02x %02x %02x\n",
			    n, ppid, type[0], type[1], info[0], info[1], info[2], info[3]);
			if (type[1] == 0x11) {
				darwin_say("battery-fg: BATT_INFO PPID %#x voltage=%d mV current=%d mA\n", ppid, voltage_mv, current_ma);
			}
			found++;
		}
	}
	if (chgr || batif || usbin) {
		uint8_t chgr_status = 0, batif_status = 0, usbin_status = 0;
		const char *problem = NULL;
		darwin_spmi_lock();
		if (chgr) problem = darwin_spmi_read(chgr, 0x06, &chgr_status, 1);
		if (problem == NULL && batif) problem = darwin_spmi_read(batif, 0x10, &batif_status, 1);
		if (problem == NULL && usbin) problem = darwin_spmi_read(usbin, 0x10, &usbin_status, 1);
		darwin_spmi_unlock();
		if (problem) {
			darwin_say("battery-fg: charger status read failed: %s\n", problem);
		} else {
			bool present = batif && !(batif_status & ((1u << 4) | (1u << 5)));
			bool usb = usbin && (usbin_status & (1u << 4));
			darwin_say("battery-fg: charger_state=%#x battery_present=%u usb_present=%u (BATIF=%#x USBIN=%#x)\n",
			    chgr_status & 7, present, usb, batif_status, usbin_status);
		}
	}
	if (batt_soc) {
		uint8_t soc_status = 0, soc_value[2] = { 0 };
		const char *problem;
		darwin_spmi_lock();
		problem = darwin_spmi_read(batt_soc, 0x06, &soc_status, 1);
		if (problem == NULL) problem = darwin_spmi_read(batt_soc, 0x09, soc_value, sizeof(soc_value));
		darwin_spmi_unlock();
		if (problem) {
			darwin_say("battery-fg: SOC direct read failed: %s\n", problem);
		} else {
			uint16_t raw = (uint16_t)soc_value[0] | (uint16_t)soc_value[1] << 8;
			darwin_say("battery-fg: SOC direct status=%#x raw=%#x percent=%u\n", soc_status, raw,
			    (unsigned)((uint32_t)raw * 100u / 0xffffu));
		}
	}
	battery_fg_bus = (struct battery_fg_bus){
		.chgr = chgr, .batif = batif, .usbin = usbin, .batt_soc = batt_soc, .batt_info = batt_info,
		.misc = misc, .chgr_channel = chgr_channel, .usbin_channel = usbin_channel,
		.misc_channel = misc_channel, .tc = tc, .pdphy = pdphy,
		.tc_channel = tc_channel, .pdphy_channel = pdphy_channel,
	};
	battery_smb5_configure(&arb);
	battery_usb_pd_init(&arb);
	if (active) {
		if (!chgr || !batif || !usbin || !batt_soc || !batt_info) {
			darwin_say("battery-fg: missing PM8150B channels, active reporting is disabled\n");
		} else {
			battery_fg_active = true;
			darwin_say("battery-fg: direct PM8150B reporting enabled\n");
			if (kernel_thread_start(battery_fg_thread, NULL, &thread) == KERN_SUCCESS) {
				thread_deallocate(thread);
			}
		}
	}
	darwin_say("battery-fg: identified %u PM8150B fuel-gauge peripherals\n", found);
}
