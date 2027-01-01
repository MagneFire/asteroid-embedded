/* What a UI action does to the settings, the clock and Bluetooth. */
#include "asteroid.h"
#include "board/drivers.h"
#include "ui/ui.h"
#include "bt/bt.h"
#include "sensors/hub.h"
#include "power.h"
#include "present.h"
#include "app.h"
#include "storage/storage.h"
#include "sched.h"
#include "actions.h"
#include "civil.h"
#include "settings.h"

/* Starting the radio holds up the main loop for a while, and the face
 * comes first. The integrated core's start goes on for up to half a
 * minute in the background. */
#define BT_TAKE_MS      2000
#define BT_CHECK_MS     40000
#define BT_RETRY_MS     10000
#define BT_RETRY_MAX_MS 640000

enum bt_step {
	BT_STEP_NONE,
	BT_STEP_START,
	BT_STEP_CHECK,
	BT_STEP_RESTART
};

static bool bt_lent, bt_off_wrist;
static enum bt_step bt_step;
static uint32_t bt_retry_ms;
static struct sched_task bt_task;

static bool bt_run(uint32_t now);

static void bt_after(uint32_t now, uint32_t wait_ms, enum bt_step step)
{
	if (!bt_task.run) {
		bt_task.name = "bt";
		bt_task.run = bt_run;
		sched_add(&bt_task);
	}
	bt_step = step;
	sched_after(&bt_task, now, wait_ms);
}

static void bt_cancel(void)
{
	bt_step = BT_STEP_NONE;
	sched_cancel(&bt_task);
}

static void bt_retry_longer(void)
{
	bt_retry_ms = !bt_retry_ms                      ? BT_RETRY_MS :
		      bt_retry_ms * 2 > BT_RETRY_MAX_MS ? BT_RETRY_MAX_MS :
							  bt_retry_ms * 2;
}

/* The setting may have turned it off, or something taken it, since the
 * restart was put off. */
static bool bt_run(uint32_t now)
{
	enum bt_step step = bt_step;
	bt_step = BT_STEP_NONE;
	if (!setting_get(SETTING_BLUETOOTH) || bt_lent || bt_off_wrist)
		return false;
	if (step == BT_STEP_RESTART) {
		if (!bt_is_running())
			return false;
		log_printf("bt: restarting\n");
		bt_host_stop();
		bt_stop();
		action_bluetooth_start();
		return false;
	}
	if (step == BT_STEP_START) {
		if (!bt_is_running())
			action_bluetooth_start();
		return false;
	}
	if (bt_is_running()) {
		bt_retry_ms = 0;
		return false;
	}
	bt_retry_longer();
	log_printf("bt: not running, trying again in %lu s\n", bt_retry_ms / 1000);
	bt_after(now, bt_retry_ms, BT_STEP_START);
	return false;
}

void action_bluetooth_start(void)
{
	if (bt_lent || bt_off_wrist)
		return;
	uint8_t addr[6];
	struct bt_info info;
	if (!bt_is_present())
		return;
	bool have_addr = !bt_addr_get(addr);
	bt_after(time_ms(), BT_CHECK_MS, BT_STEP_CHECK);
	if (bt_start(have_addr ? addr : NULL, &info)) {
		log_printf("bt: %s failed (%d)\n", info.failed, info.status);
		return;
	}
	if (info.host_later)
		return;
	int ret = bt_host_start();
	if (ret)
		log_printf("bt: host failed (%d)\n", ret);
}

void action_bluetooth_restart(void)
{
	if (bt_step == BT_STEP_RESTART)
		return;
	bt_after(time_ms(), bt_retry_ms, BT_STEP_RESTART);
	bt_retry_longer();
}

void action_bluetooth_cancel_restart(void)
{
	bt_cancel();
	bt_retry_ms = 0;
}

/* The radio off for one reason, or on again once no reason is left. */
static void bt_hold(bool down, const char *why, uint32_t now)
{
	if (down) {
		bt_cancel();
		if (bt_is_running()) {
			bt_host_stop();
			bt_stop();
			log_printf("bt: off while %s\n", why);
		}
		return;
	}
	if (bt_lent || bt_off_wrist || !setting_get(SETTING_BLUETOOTH) || bt_is_running())
		return;
	bt_after(now, BT_TAKE_MS, BT_STEP_START);
}

void action_bluetooth_lend(bool to_ap, uint32_t now)
{
	bt_lent = to_ap;
	bt_hold(to_ap, "the AP has the panel", now);
}

void action_bluetooth_off_wrist(bool down, uint32_t now)
{
	bt_off_wrist = down;
	bt_hold(down, "off-wrist", now);
}

#ifdef SOC_RESET_WATCH
/* The watch's own values, its boot history, and what the AP set: with
 * the AP off nothing sets the mode again. */
static const char *const reset_keeps[] = { "bt.addr", "haptics.cal", "rtc_offset", "events",
					   "ap.mode", "ap.zone",     "ap.take",    "ap.fade" };

/* Everything else in the store goes, and the reboot starts every service
 * from what a first boot finds. Returns only if the store could not be
 * wiped. */
int action_reset_watch(void)
{
	int ret = kv_wipe(reset_keeps, ARRAY_SIZE(reset_keeps));
	if (ret < 0) {
		log_printf("reset: store not wiped (%d)\n", ret);
		return ret;
	}
	log_printf("reset: store wiped%s, rebooting\n", ret ? ", its second copy not" : "");
	/* reboot() writes changed settings back; none may be left over. */
	settings_forget();
	reboot();
}
#endif

/* A setting changed from the UI: store it and put it into effect. */
void action_setting_toggled(int s)
{
	if (s == SETTING_BRIGHTNESS || s == UI_BRIGHTNESS_DOWN || s == UI_BRIGHTNESS_UP) {
		int b = setting_get(SETTING_BRIGHTNESS);
		if (s == SETTING_BRIGHTNESS)
			b = b >= 100 ? 25 : (b / 25 + 1) * 25;
		else
			b = s == UI_BRIGHTNESS_UP ? (b + 10 > 100 ? 100 : b + 10) :
						    (b - 10 < 10 ? 10 : b - 10);
		setting_set(SETTING_BRIGHTNESS, b);
		power_set_brightness();
	} else if (s >= UI_WATCHFACE_FIRST && s < UI_WATCHFACE_FIRST + 2) {
		setting_set(SETTING_WATCHFACE, s - UI_WATCHFACE_FIRST);
	} else if (s >= UI_LAUNCHER_FIRST && s < UI_LAUNCHER_FIRST + UI_LAUNCHERS) {
		setting_set(SETTING_LAUNCHER, s - UI_LAUNCHER_FIRST);
	} else if (s == UI_LOCK) {
		power_request(true);
	} else if (s == UI_OPEN_SETTINGS) {
		app_open(UI_APP_SETTINGS);
	} else if (s == UI_CINEMA) {
		power_set_cinema(!power_is_cinema_on());
	} else if (s == UI_HANDS_OPEN || s == UI_HANDS_CLOSE) {
		app_hands_calibrate(s == UI_HANDS_OPEN);
	} else if (s >= UI_HANDS_MINUTE_CW && s <= UI_HANDS_HOUR_CCW) {
		hands_calibrate(s >= UI_HANDS_HOUR_CW, (s - UI_HANDS_MINUTE_CW) & 1, 1);
	} else if (s == UI_TIMEPIECE) {
		log_printf("timepiece\n");
		power_timepiece();
	} else if (s == UI_REBOOT || s == UI_POWER_OFF) {
		log_printf("%s\n", s == UI_REBOOT ? "rebooting" : "powering off");
		if (s == UI_POWER_OFF) {
			power_screen_gone();
			power_off_arm();
		}
		reboot();
	} else if (s == UI_BOOTLOADER || s == UI_RECOVERY) {
		log_printf("rebooting to %s\n", s == UI_BOOTLOADER ? "bootloader" : "recovery");
		reboot_target = s == UI_BOOTLOADER ? REBOOT_BOOTLOADER : REBOOT_RECOVERY;
		reboot();
	} else if (s == UI_PAIR_REJECT || s == UI_PAIR_ACCEPT) {
		bt_pairing_reply(s == UI_PAIR_ACCEPT);
	} else if (s == UI_FORGET_PHONE) {
		log_printf("bt: %s\n",
			   bt_store_clear() ? "could not forget the phone" : "phone forgotten");
		bt_host_disconnect();
		ui_set_connected(bt_host_is_connected());
		ui_set_bonded(bt_store_has_bond());
#ifdef SOC_RESET_WATCH
	} else if (s == UI_RESET_WATCH) {
		action_reset_watch();
#endif
	} else if (s == SETTING_BLUETOOTH) {
		bool on = !setting_get(SETTING_BLUETOOTH);
		setting_set(SETTING_BLUETOOTH, on);
		action_bluetooth_cancel_restart();
		if (on) {
			action_bluetooth_start();
		} else {
			bt_host_stop();
			bt_stop();
		}
	} else if (s >= UI_QUICK_FIRST && s < UI_QUICK_FIRST + UI_QUICK_TOGGLES) {
		setting_set(SETTING_QUICK_HIDDEN,
			    setting_get(SETTING_QUICK_HIDDEN) ^ 1 << (s - UI_QUICK_FIRST));
	} else if (s == SETTING_NIGHTSTAND || s == SETTING_AUTO_BRIGHTNESS) {
		setting_set((enum setting)s, !setting_get((enum setting)s));
		power_set_brightness();
	} else if (s >= 0 && s < SETTINGS) {
		setting_set((enum setting)s, !setting_get((enum setting)s));
	}
	present_settings();
}

/* The clock set by hand: the time of day in minutes, keeping the date,
 * or a date, keeping the time. */
void action_set_clock(int kind, int v)
{
	struct civil c;
	civil_from_epoch(rtc_read(), &c);
	if (kind == UI_EVENT_TIME_SET) {
		if (v < 0 || v >= 24 * 60)
			return;
		c.hour = (uint32_t)v / 60;
		c.minute = (uint32_t)v % 60;
		c.second = 0;
	} else {
		uint32_t day = v & 31, month = v >> 5 & 15, year = 2000 + (v >> 9 & 127);
		bool leap = year % 4 == 0 && (year % 100 || year % 400 == 0);
		uint32_t days = month == 2 ? 28u + leap : 30 + ((month + month / 8) & 1);
		if (v < 0 || month < 1 || month > 12 || day < 1 || year > 2099)
			return;
		c.day = day > days ? days : day;
		c.month = month;
		c.year = year;
	}
	rtc_write(epoch_from_civil(&c));
	hub_set_time();
	hands_set_time();
	log_printf("clock set to %04lu-%02lu-%02lu %02lu:%02lu\n", c.year, c.month, c.day, c.hour,
		   c.minute);
}

/* A setting set to a value from the UI, kept to the steps it offers. */
void action_setting_value(int s, int v)
{
	if (s == SETTING_NIGHTSTAND_BRIGHTNESS && v >= 10 && v <= 100) {
		setting_set(SETTING_NIGHTSTAND_BRIGHTNESS, v / 10 * 10);
		power_set_brightness();
	} else if (s == SETTING_NIGHTSTAND_DELAY && v >= 0 && v <= 30) {
		setting_set(SETTING_NIGHTSTAND_DELAY, v / 5 * 5);
	} else if (s == SETTING_BURN_IN && v >= 0 && v <= 3) {
		setting_set(SETTING_BURN_IN, v);
	} else if (s == SETTING_TILT && v >= TILT_OFF && v <= TILT_LIGHT) {
		setting_set(SETTING_TILT, v);
	} else if (s == SETTING_TILT_LIGHT_COLOR && v >= TILT_LIGHT_AUTO && v <= TILT_LIGHT_RED) {
		setting_set(SETTING_TILT_LIGHT_COLOR, v);
	} else if (s == SETTING_STEP_GOAL && v >= 1 && v <= STEP_GOAL_MAX) {
		setting_set(SETTING_STEP_GOAL, v);
	} else if (s == SETTING_HEIGHT && v >= 100 && v <= 230) {
		setting_set(SETTING_HEIGHT, v);
	} else if (s == SETTING_WEIGHT && v >= 30 && v <= 200) {
		setting_set(SETTING_WEIGHT, v);
	} else if (s == SETTING_HR_INTERVAL &&
		   (v == 0 || v == 5 || v == 10 || v == 30 || v == 60)) {
		setting_set(SETTING_HR_INTERVAL, v);
	} else if (s == SETTING_AGE && v >= 10 && v <= 99) {
		setting_set(SETTING_AGE, v);
	}
	present_settings();
}
