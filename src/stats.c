/* What the log says about the running system: each second awake, and
 * asleep at most each minute, on a wake for something else unless the
 * build has ASLEEP_STATS. A build-time TEST hangs or faults here on
 * purpose to exercise the crash path. */
#include "asteroid.h"
#include "board/drivers.h"
#include "usb/usb.h"
#include "display/display.h"
#include "input/touch.h"
#include "frame.h"
#include "power.h"
#include "stats.h"
#include "config.h"
#include "bt/bt.h"

#define ASLEEP_STATS_MS 60000

static uint32_t start_t, last_t, frames0;

void stats_init(uint32_t start)
{
	start_t = start;
	frames0 = display_get_frames();
}

/* In tenths of a milliamp, as a change asleep is often less than one. */
static const char *tenths(int32_t ua, char *s)
{
	int32_t t = (ua < 0 ? -ua : ua) / 100;
	snprintf(s, 16, "%s%ld.%ld", ua < 0 && t ? "-" : "", t / 10, t % 10);
	return s;
}

/* A gauge without an average of its own gives a reading that can be
 * minutes old while asleep, so the line says how old it is. */
static const char *current(bool now_too)
{
	static char text[64];
	char avg[16];
	if (!batt_has_current_age()) {
		if (now_too)
			snprintf(text, sizeof text, "battery %ld mA, %s mA average",
				 batt_read_ua() / 1000, tenths(batt_take_avg_ua(), avg));
		else
			snprintf(text, sizeof text, "%s mA average",
				 tenths(batt_take_avg_ua(), avg));
	} else if (batt_get_ua_age_ms() == UINT32_MAX) {
		snprintf(text, sizeof text, "no battery current yet");
	} else {
		snprintf(text, sizeof text, "battery %ld mA read %lu s ago", batt_read_ua() / 1000,
			 batt_get_ua_age_ms() / 1000);
	}
	return text;
}

/* How long the root clock ran in the deep idle since the last line,
 * where the SoC counts it. */
static const char *root_on(void)
{
	static char text[24];
	text[0] = 0;
#ifdef SOC_ROOT_ON
	uint32_t share = cpu_idle_take_root_share();
	if (share != UINT32_MAX)
		snprintf(text, sizeof text, ", root on %lu.%lu%%", share / 10, share % 10);
#endif
	return text;
}

static void asleep_line(uint32_t now)
{
	uint32_t pc, pcc, pcb;
	cpu_idle_stats(&pc, &pcc, &pcb);
	char deep[128] = "";
#ifdef SOC_IDLE_TEXT
	cpu_idle_text(deep, sizeof deep);
#endif
	log_printf("power: asleep %lu s, %lu wakeups, %lu/%lu/%lu collapses, %s%s%s\n",
		   (now - last_t) / 1000, power_take_wakeups(), pc, pcc, pcb, current(false),
		   root_on(), deep);
	log_printf("power: woke for %s\n", power_take_woke_by());
	bt_transport_log();
	last_t = now;
}

/* The pass that wakes the watch is already awake for stats_poll. */
void stats_woke(uint32_t now)
{
	if (now - last_t >= 1000)
		asleep_line(now);
}

#if defined(TEST_OVERFLOW)
static uint32_t __attribute__((noinline)) overflow(uint32_t depth)
{
	volatile uint32_t buf[64];
	buf[0] = depth;
	return depth ? overflow(depth + 1) + buf[0] : 0;
}
#endif

void stats_poll(uint32_t now, bool awake)
{
	if (!awake && now - last_t >= ASLEEP_STATS_MS)
		asleep_line(now);
	if (awake && now - last_t >= 1000) {
		last_t = now;
#ifdef SOC_ROOT_ON
		cpu_idle_clear_root_share(); /* the asleep line counts the asleep stretch only */
#endif
#ifdef SOC_IDLE_TEXT
		char deep[128];
		cpu_idle_text(deep, sizeof deep);
#endif
		uint32_t rx, tx, att, terr;
		usb_stats(&rx, &tx);
		touch_stats(&att, &terr);
		log_printf(
			"tick %lu, %lu fps, rtc %lu, battery %lu mV, %s, usb %lu/%lu, touch %lu/%lu\n",
			(now - start_t) / 1000, display_get_frames() - frames0, rtc_read(),
			batt_read_mv(), batt_read_status(), rx, tx, att, terr);
		frames0 = display_get_frames();
		uint32_t slept = power_take_slept_ms(now), idle = power_take_idle_us() / 10000;
		uint32_t pc, pcc, pcb;
		cpu_idle_stats(&pc, &pcc, &pcb);
		log_printf(
			"power: %s, asleep %lu%% of the last second, idle %lu%%, %lu wakeups, %lu/%lu/%lu collapses, %s\n",
			awake ? "awake" : "asleep", slept > 1000 ? 100 : slept / 10,
			idle > 100 ? 100 : idle, power_take_wakeups(), pc, pcc, pcb, current(true));
		frame_log();
#if defined(TEST_HANG)
		if (now - start_t >= 2000) {
			log_printf("test: hanging the main loop\n");
			for (;;)
				;
		}
#elif defined(TEST_ABORT)
		if (now - start_t >= 2000) {
			log_printf("test: data abort\n");
			*(volatile uint32_t *)0xe0000000u = 1;
		}
#elif defined(TEST_OVERFLOW)
		if (now - start_t >= 2000) {
			log_printf("test: stack overflow\n");
			overflow(1);
		}
#endif
	}
}

uint32_t stats_get_awake_next_ms(uint32_t now)
{
	return ms_left(last_t, 1000, now);
}

/* The time to the next line asleep. */
uint32_t stats_get_next_ms(void)
{
	uint32_t stats = ASLEEP_STATS_MS - (time_ms() - last_t);
	return stats > ASLEEP_STATS_MS ? 1 : stats;
}
