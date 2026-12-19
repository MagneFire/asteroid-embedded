/* What the watch does between its drivers and the UI: UI actions, the
 * inputs that wake it, the apps that keep it awake and what follows a
 * sleep or wake. */
#include <string.h>
#include "asteroid.h"
#include "display/display.h"
#include "input/touch.h"
#include "ui/ui.h"
#include "ui/stack.h"
#include "ui/rotation.h"
#include "bt/bt.h"
#include "storage/emmc.h"
#include "notify/notify.h"
#include "sensors/floors.h"
#include "sensors/hub.h"
#include "sensors/steps.h"
#include "sensors/orient.h"
#include "media/media.h"
#include "weather/weather.h"
#include "alarm.h"
#include "clockapps.h"
#include "calc.h"
#include "compass_app.h"
#include "game.h"
#include "agenda.h"
#include "workout.h"
#include "hrlog.h"
#include "power.h"
#include "frame.h"
#include "present.h"
#include "sched.h"
#include "stats.h"
#include "actions.h"
#include "app.h"
#include "handpose.h"
#include "input/crown_steps.h"
#include "config.h"

#define BT_START_MS 2000
/* Turning with the watch reads the accelerometer from the main loop. */
#define ACCEL_POLL_MS 100
/* A sensor that gives no second reading lets the screen go off after
 * this, rather than holding it and the sensor on. */
#define HR_HOLD_MS 60000
/* How far one count of the crown scrolls. */
#define CROWN_PX 4

static const char wake_by_touch[] = "touch";
static bool hands_cal_wanted;
static struct handpose_state hands;
static struct crown_steps crown;
static struct crown_page crown_notes;

static struct app_caps caps;
#define have_display    caps.display
#define have_ui         caps.ui
#define have_touch      caps.touch
#define have_haptics    caps.haptics
#define have_hub        caps.hub
#define have_heart_rate caps.heart_rate

static bool was_logging, steps_awake, was_lit, was_diamonds, wake_touch, down_seen, turning,
	was_measuring;
static struct key_state key_state;
static uint32_t shown_bpm, down_t, measure_t;
static unsigned seen_readings;
static int down_x, down_y, last_x, last_y;
/* For the gesture line: how the reports and the passes kept up while the
 * finger was down, to tell a stall in the touch reports from one in the
 * main loop. */
static uint32_t drag_errors, drag_reports, drag_down_ms, drag_last_ms, drag_gap_ms, drag_gap_at,
	drag_burst, drag_pass_us, drag_woke_ms;
static const char *drag_pass_part;
static bool drag_silent;
static struct orient orient;
static bool probing, bt_low, bt_deep;
static enum off_wrist_state hub_wrist;
static uint32_t probe_t, probe_minute;

static void tasks_init(uint32_t now);

void app_init(const struct app_caps *c)
{
	caps = *c;
	orient_reset(&orient);
	tasks_init(time_ms());
	/* The first frame already shows the chosen face. */
	if (have_ui)
		present_settings();
}

void app_open(int app)
{
	if (!ui_has_app(app))
		return;
	struct ui_colors c;
	frame_app_colors(ui_app_colors(app, &c) ? &c : NULL);
	/* The calculator starts over each time, as the app does. */
	if (app == UI_APP_CALCULATOR) {
		calc_reset();
		present_calc();
	}
	/* It opens on today, as the app does. */
	if (app == UI_APP_AGENDA) {
		struct civil d;
		civil_from_epoch(rtc_read(), &d);
		present_agenda_day((d.year - 2000) << 9 | d.month << 5 | d.day);
	}
	if (app == UI_APP_ACTIVITY || app == UI_APP_STEPS) {
		if (have_hub)
			steps_poll();
		present_activity();
	}
	if (app == UI_APP_ACTIVITY) {
		present_workout();
		present_heart_log();
	}
#ifdef HAVE_COMPASS
	compass_app_page(app == UI_APP_COMPASS);
#endif
	ui_set_app(app);
	stack_open_app();
}

/* An event edited in the Agenda app keeps its title, as the watch cannot
 * type one. */
static void agenda_edited(const struct ui_event *e)
{
	if (e->kind == UI_EVENT_AGENDA_DELETE) {
		if (e->value >= 0)
			agenda_delete((unsigned)e->value);
	} else {
		uint32_t i = (uint32_t)e->value & 0xff, date = (uint32_t)e->value >> 8,
			 t = (uint32_t)e->arg;
		struct agenda_event v = { (uint16_t)(2000 + (date >> 9)),
					  (uint8_t)(date >> 5 & 15),
					  (uint8_t)(date & 31),
					  (uint16_t)(t >> 16),
					  (uint16_t)t,
					  "" };
		const struct agenda_event *old = agenda_get(i);
		if (old)
			memcpy(v.title, old->title, AGENDA_TITLE);
		if (agenda_set(old ? i : AGENDA_EVENTS, &v) < 0)
			log_printf("agenda: not added, full or not a date\n");
	}
	present_agenda();
}

static bool console_settings;

void settings_changed(void)
{
	console_settings = true;
}

/* Some time after boot, so the first frames are not held up. */
static bool start_run(uint32_t now)
{
	weather_load();
	if (have_hub)
		steps_init();
	workout_init();
	hrlog_init();
	if (setting_get(SETTING_BLUETOOTH))
		action_bluetooth_start();
	if (have_display)
		power_set_brightness();
	if (have_ui) {
		present_settings();
		ui_set_build(build_id);
		clockapps_show_alarms();
		present_agenda();
	}
	return false;
}

/* Work that only has to happen now and then, lazily so it adds no
 * wakeups: asleep it runs when something else wakes the watch. The
 * charger keeps its own 1 s, so it is asked more often than that. */
static struct sched_task start_task, charger_task, notify_task, cable_task, settings_task,
	weather_task, steps_task, steps_asleep_task, steps_flush_task, floors_task,
	floors_keep_task;

static bool charger_run(uint32_t now)
{
	batt_poll();
	sched_after(&charger_task, now, 500);
	return false;
}

static bool notify_run(uint32_t now)
{
	notify_tick(rtc_read());
	sched_after(&notify_task, now, 1000);
	return false;
}

/* Only a cable plugged in raises an interrupt. */
static bool cable_run(uint32_t now)
{
	usb_cable(batt_usb(), false);
	sched_after(&cable_task, now, 1000);
	return false;
}

static bool settings_run(uint32_t now)
{
	settings_poll(now);
	sched_after(&settings_task, now, 1000);
	return false;
}

static bool weather_run(uint32_t now)
{
	present_weather();
	sched_after(&weather_task, now, 1000);
	return false;
}

/* Not lazy: a day that ends while the watch sleeps gets its own steps,
 * not the next morning's. */
static bool steps_run(uint32_t now)
{
	if (have_hub && steps_poll() && have_ui)
		present_activity();
	sched_after(&steps_task, now, steps_next_ms());
	return false;
}

/* Asleep, the counts the hub sent are taken in on the next wake, so the
 * midnight task finds none left over; on screen present_clock polls.
 * Midnight is worked out again each time, for a clock set either way. */
static bool steps_asleep_run(uint32_t now)
{
	if (!power_awake()) {
		if (have_hub && steps_poll() && have_ui)
			present_activity();
		sched_after(&steps_task, now, steps_next_ms());
	}
	sched_after(&steps_asleep_task, now, 1000);
	return false;
}

static bool floors_run(uint32_t now)
{
	if (floors_poll(now) && have_ui)
		present_activity();
	sched_after(&floors_task, now, FLOORS_MS);
	return false;
}

/* Not lazy: asleep nothing else may wake the watch in time. */
static bool floors_keep_run(uint32_t now)
{
	floors_run(now);
	sched_after(&floors_keep_task, now, FLOORS_KEEP_MS);
	return false;
}

/* A minute before midnight, so the steps a hub holds back go into the
 * day that ends. */
static uint32_t steps_flush_next_ms(void)
{
	uint32_t left = 86400 - rtc_read() % 86400;
	return (left > 60 ? left - 60 : left + 86400 - 60) * 1000;
}

static bool steps_flush_run(uint32_t now)
{
	if (have_hub && !power_awake())
		hub_flush_steps();
	sched_after(&steps_flush_task, now, steps_flush_next_ms());
	return false;
}

static void tasks_init(uint32_t now)
{
	static const struct {
		struct sched_task *t;
		const char *name;
		bool (*run)(uint32_t);
	} list[] = {
		{ &charger_task, "charger", charger_run },
		{ &notify_task, "notify", notify_run },
		{ &cable_task, "cable", cable_run },
		{ &settings_task, "settings", settings_run },
		{ &weather_task, "weather", weather_run },
		{ &steps_asleep_task, "steps asleep", steps_asleep_run },
	};

	for (unsigned i = 0; i < ARRAY_SIZE(list); i++) {
		list[i].t->name = list[i].name;
		list[i].t->run = list[i].run;
		list[i].t->lazy = true;
		sched_add(list[i].t);
		sched_at(list[i].t, now);
	}
	start_task.name = "start";
	start_task.run = start_run;
	sched_add(&start_task);
	sched_after(&start_task, now, BT_START_MS);
	steps_task.name = "steps";
	steps_task.run = steps_run;
	sched_add(&steps_task);
	sched_after(&steps_task, now, steps_next_ms());
	steps_flush_task.name = "steps flush";
	steps_flush_task.run = steps_flush_run;
	sched_add(&steps_flush_task);
	sched_after(&steps_flush_task, now, steps_flush_next_ms());
	if (have_hub && hub_has_pressure()) {
		floors_task.name = "floors";
		floors_task.run = floors_run;
		floors_task.lazy = true;
		sched_add(&floors_task);
		sched_after(&floors_task, now, FLOORS_MS);
	}
	if (have_hub && hub_has_climbs()) {
		floors_keep_task.name = "floors keep";
		floors_keep_task.run = floors_keep_run;
		sched_add(&floors_keep_task);
		sched_after(&floors_keep_task, now, FLOORS_KEEP_MS);
	}
}

/* The hub's tilt wake is on only while the screen sleeps, or with it
 * on too for a hub that tells lowers from what the raise that lit it
 * did; while the AP has the panel the watch's own wakes are dropped. */
static void app_tilt(void)
{
	static int tilt_on = -1;
	bool lent = power_display_lent();
	bool want_tilt = (!power_awake() || hub_has_tilt_screen()) && !lent &&
			 setting_get(SETTING_TILT) != TILT_OFF;
	if (want_tilt != tilt_on) {
		hub_tilt_on(want_tilt);
		tilt_on = want_tilt;
	}
	hub_tilt_screen(lent ? HUB_SCREEN_UNKNOWN : power_awake() ? HUB_SCREEN_ON : HUB_SCREEN_OFF);
}

/* The heart rate measured in the background, which off the wrist or on
 * the charger would find nothing. */
static bool hr_background(void)
{
	return have_heart_rate && power_off_wrist() == OFF_WRIST_ACTIVE && !batt_cable();
}

static unsigned hr_interval(void)
{
	return hr_background() ? setting_get(SETTING_HR_INTERVAL) : 0;
}

/* Background heart rate counts only with an interval set; without the
 * face, a wake of its own is only for what off the wrist would stop. */
static struct off_wrist_probe probe_state(uint32_t now)
{
	return (struct off_wrist_probe){
		.state = power_off_wrist(),
		.allowed = !power_awake() && !power_display_lent() && !batt_cable() &&
			   setting_get(SETTING_OFF_WRIST) && hub_has_accel() && hub_on_wrist() < 0,
		.ambient = power_ambient(),
		.timed = bt_running() || hr_interval() > 0,
		/* A wear sensor apart from the hub is read only on a pass,
		 * so it notices nothing by itself. */
		.sparse = setting_get(SETTING_TILT) == TILT_OFF && hub_on_wrist() < 0,
		.next_state_ms = power_off_wrist_next_ms(now),
		.minute = rtc_read() / 60,
		.last_minute = probe_minute,
		.last = probe_t,
	};
}

static void probe_end(void)
{
	probing = false;
	hub_accel_hold(HUB_ACCEL_STILL, false);
}

/* Asleep, one accelerometer sample tells a watch that was put down from
 * one that moved (see off_wrist_probe_due). A hub that answers at once
 * gives it in the same pass; a slower one is polled until
 * off_wrist_probe_expired. */
static void probe(uint32_t now)
{
	struct off_wrist_probe p = probe_state(now);
	if (probing && !p.allowed) {
		probe_end();
		return;
	}
	if (!probing) {
		if (!off_wrist_probe_due(&p, now))
			return;
		probing = true;
		probe_t = now;
		probe_minute = p.minute;
		hub_accel_hold(HUB_ACCEL_STILL, true);
	}
	int16_t v[3];
	bool got = hub_accel(v);
	if (got)
		power_off_wrist_accel(v, now);
	if (got || off_wrist_probe_expired(probe_t, now))
		probe_end();
}

/* Off the wrist the radio advertises and keeps the link slowly, and on
 * a shelf it is off. */
static void off_wrist_pass(uint32_t now)
{
	power_off_wrist_steps(steps_activity().steps, now);
	bool on = setting_get(SETTING_OFF_WRIST);
	wear_enable(on);
	if (on)
		wear_poll();
	power_off_wrist_hw(wear_on_wrist(), now);
	probe(now);
	enum off_wrist_state st = power_off_wrist_step(now);
	if (st != hub_wrist) {
		hub_wrist = st;
		hub_off_wrist(st);
	}
	if ((st >= OFF_WRIST_IDLE) != bt_low) {
		bt_low = !bt_low;
		bt_host_set_low_power(bt_low);
	}
	/* Not in the middle of pairing, or the code on the screen would
	 * lead nowhere. */
	if ((st == OFF_WRIST_DEEP) != bt_deep && !(st == OFF_WRIST_DEEP && bt_passkey() >= 0)) {
		bt_deep = !bt_deep;
		action_bluetooth_off_wrist(bt_deep, now);
	}
}

void app_sensors(uint32_t now)
{
	if (have_hub) {
		hub_poll();
		app_tilt();
		bool tilted = hub_tilted();
		if (tilted)
			power_on_wrist("tilt", now);
		off_wrist_pass(now);
		if (tilted && !power_awake()) {
			int tilt = setting_get(SETTING_TILT);
			if (tilt == TILT_WAKE)
				power_wake("tilt");
			else if (tilt == TILT_FACE || tilt == TILT_LIGHT)
				power_peek("tilt", tilt == TILT_LIGHT);
		}
		if (steps_awake && !power_awake())
			steps_save();
		steps_awake = power_awake();
		/* The heart rate sensor runs while the Heart Rate app is on
		 * screen; until its second reading the screen stays on, as
		 * asteroid-hrm keeps the display from blanking until it has
		 * a previous rate. */
		bool measure = have_ui && power_awake() && ui_app_open() == UI_APP_HEART_RATE;
		unsigned readings = 0;
		uint32_t bpm = hub_heart_rate(NULL, &readings);
		bpm = bpm == HUB_NONE ? 0 : bpm;
		/* A hub that logs the rate by itself does so every five
		 * minutes; the log takes in what it took. Otherwise the log
		 * keeps the second reading, as the app above waits for it
		 * too. */
		bool passive = have_heart_rate && hub_has_passive();
		unsigned interval = hr_interval();
		if (passive) {
			uint32_t t[8];
			uint8_t b[8];
			unsigned n;
			hub_passive_on(interval > 0);
			while ((n = hub_passive(t, b, ARRAY_SIZE(t)))) {
				hrlog_add(t, b, n);
				if (have_ui)
					present_heart_log();
			}
		}
		/* What the hub logged with the watch off, newer than the log
		 * and spaced as the setting asks: it measured every 30 s. */
		if (have_heart_rate) {
			uint32_t t[8], keep_t[8], gap = setting_get(SETTING_HR_INTERVAL) * 60;
			uint8_t b[8], keep_b[8];
			unsigned n;
			while ((n = hub_heart_log(t, b, ARRAY_SIZE(t)))) {
				unsigned k = 0;
				for (unsigned i = 0; i < n; i++)
					if (gap && t[i] >= hrlog_last() + gap &&
					    (!k || t[i] >= keep_t[k - 1] + gap)) {
						keep_t[k] = t[i];
						keep_b[k++] = b[i];
					}
				hrlog_add(keep_t, keep_b, k);
				if (k && have_ui)
					present_heart_log();
			}
		}
		bool bare = false;
		bool logging = have_heart_rate && !passive &&
			       hrlog_poll(now, rtc_read(), interval, readings >= 2 ? bpm : 0,
					  hub_heart_contact(), &bare);
		if (bare)
			power_off_wrist_no_contact(now);
		if (was_logging && !logging && have_ui)
			present_heart_log();
		was_logging = logging;
		hub_heart_rate_on(measure || logging || (have_heart_rate && workout_running()));
		if (readings > seen_readings && bpm)
			workout_heart_rate(bpm);
		seen_readings = readings;
		if (bpm != shown_bpm) {
			ui_set_heart_rate(shown_bpm = bpm);
			if (workout_running())
				present_workout();
		}
		if (measure && !was_measuring)
			measure_t = now;
		was_measuring = measure;
		if (measure && readings < 2 && now - measure_t < HR_HOLD_MS)
			power_activity(now);
#ifdef HAVE_COMPASS
		compass_app_pass(have_ui && power_awake() && !power_display_lent() &&
					 ui_app_open() == UI_APP_COMPASS,
				 now);
#endif
		/* In nightstand mode the screen turns with the watch, as
		 * the launcher's OrientationSensor turns it, the sensor on
		 * while the screen is; the always-on face keeps the turn. */
		bool turn = have_ui && setting_get(SETTING_NIGHTSTAND_ROTATE) && power_nightstand();
		turning = turn && power_awake();
		hub_accel_on(turning);
		int16_t g[3];
		if (turning && hub_accel(g))
			orient_update(&orient, g, now);
		if (!turn)
			orient_reset(&orient);
		rotation_set(orient.angle, now);
	}
}

void app_flashlight(uint32_t now)
{
	/* The Flashlight app keeps the screen on and, while its light
	 * is on, at full brightness, as asteroid-flashlight sets the
	 * maximum brightness and puts the setting back when it ends.
	 * As a page of the strip it keeps it on only while lit. */
	bool flashlight = have_ui && ui_app_open() == UI_APP_FLASHLIGHT;
	bool lit = flashlight && ui_flashlight_on();
	if (flashlight && (lit || ui_has_panel(UI_PANEL_BOTTOM)) && power_awake())
		power_activity(now);
	if (lit != was_lit && power_awake()) {
		was_lit = lit;
		if (lit)
			display_set_brightness(255);
		else if (have_display)
			power_set_brightness();
	}
	power_light(now, lit);
}

void app_touch(uint32_t now)
{
	struct touch t;
	bool palm = false;
	uint32_t drained = 0;
	while (have_touch && touch_poll(&t)) {
		if (down_seen && ++drained > drag_burst)
			drag_burst = drained;
		if (t.event == TOUCH_PALM) {
			log_printf("touch: palm\n");
			if (power_awake()) {
				power_request(true);
			} else {
				palm = true;
				wake_touch = false;
				power_wake_cancel(wake_by_touch);
			}
			continue;
		}
		if (t.event == TOUCH_DOWN)
			power_on_wrist("touch", now);
		enum touch_use use = power_policy_touch(&wake_touch, power_awake(),
							setting_get(SETTING_TAP),
							t.event == TOUCH_DOWN, t.event == TOUCH_UP);
		if (use == TOUCH_WAKE) {
			if (palm)
				wake_touch = false;
			else
				power_wake(wake_by_touch);
		}
		if (use != TOUCH_USE)
			continue;
		power_activity(now);
		/* A move to where the finger already is keeps the UI from
		 * taking the touch as a tap. */
		if (t.event == TOUCH_MOVE && t.x == last_x && t.y == last_y)
			continue;
		last_x = t.x;
		last_y = t.y;
		if (have_ui)
			rotation_touch(&t.x, &t.y);
		if (have_ui)
			ui_set_touch_ms(t.ms);
		if (have_ui)
			stack_touch(t.event == TOUCH_DOWN ? UI_TOUCH_DOWN :
				    t.event == TOUCH_UP   ? UI_TOUCH_UP :
							    UI_TOUCH_MOVE,
				    t.x, t.y, now);
		if (t.event == TOUCH_DOWN) {
			down_x = t.x;
			down_y = t.y;
			down_t = now;
			down_seen = true;
			drag_reports = drag_gap_ms = drag_gap_at = drag_burst = drag_pass_us = 0;
			uint32_t att;
			touch_stats(&att, &drag_errors);
			drag_down_ms = drag_last_ms = t.ms;
			drag_silent = false;
		} else if (down_seen && t.ms - drag_last_ms > drag_gap_ms) {
			drag_gap_ms = t.ms - drag_last_ms;
			drag_gap_at = drag_last_ms - drag_down_ms;
		}
		drag_reports++;
		drag_last_ms = t.ms;
		if (t.event == TOUCH_UP && down_seen) {
			down_seen = false;
			int dx = t.x - down_x, dy = t.y - down_y;
			const char *g = "tap";
			if (dx * dx + dy * dy > 40 * 40)
				g = (dx * dx > dy * dy) ? (dx > 0 ? "swipe right" : "swipe left") :
							  (dy > 0 ? "swipe down" : "swipe up");
			uint32_t att, err;
			touch_stats(&att, &err);
			log_printf(
				"gesture: %s (%d,%d -> %d,%d in %lu ms), %lu ms after wake, %lu reports, %lu touch errors, "
				"longest gap %lu ms at %lu ms, up to %lu in a pass, slowest pass %lu us (%s)\n",
				g, down_x, down_y, t.x, t.y, t.ms - drag_down_ms,
				down_t - drag_woke_ms, drag_reports, err - drag_errors, drag_gap_ms,
				drag_gap_at, drag_burst, drag_pass_us,
				drag_pass_part ? drag_pass_part : "-");
		}
		frame_touch_dot(t.down ? t.x : -1, t.y);
	}
}

void app_pass(uint32_t now, uint32_t us, const char *part, uint32_t woke_ms)
{
	drag_woke_ms = woke_ms;
	if (!down_seen)
		return;
	if (us > drag_pass_us) {
		drag_pass_us = us;
		drag_pass_part = part;
	}
	/* Reports are stamped when they come in, which can be after the
	 * pass began. */
	if (!drag_silent && (int32_t)(now - drag_last_ms) >= 1000) {
		drag_silent = true;
		log_printf(
			"gesture: no touch report for 1 s while down, %lu reports, slowest pass %lu us (%s)\n",
			drag_reports, drag_pass_us, drag_pass_part ? drag_pass_part : "-");
	}
}

void app_cable(uint32_t now)
{
	if (batt_cable_irq() && batt_cable()) {
		log_printf("usb: cable plugged in\n");
		power_on_wrist("cable", now);
		usb_cable(batt_usb(), true);
		power_charger_plugged(now);
	}
}

static void key_pressed(uint32_t now)
{
	const char *name = power_key_name();
	if (name)
		log_printf("key: %s\n", name);
	power_on_wrist("key", now);
	if (power_awake())
		power_request(true);
	else
		power_wake("key");
}

void app_key(uint32_t now, bool irq)
{
	switch (power_policy_key(&key_state, power_key(), irq, power_awake(), now)) {
	case KEY_NONE:
		break;
	case KEY_PRESS:
		key_pressed(now);
		break;
	case KEY_REBOOT:
		log_printf("rebooting on power key\n");
		reboot();
		break;
	}
}

void app_tick(uint32_t now)
{
	if (clockapps_tick(now) && !power_awake())
		power_wake("alarm");
	if (clockapps_ringing())
		power_activity(now);
}

void app_ui_events(uint32_t now)
{
	for (struct ui_event e; have_ui && ui_next_event(&e);) {
		int a = e.value;
		power_activity(now);
		switch (e.kind) {
		case UI_EVENT_SETTING:
			action_setting_toggled(a);
			break;
		case UI_EVENT_APP:
			app_open(a);
			break;
		case UI_EVENT_MEDIA:
			media_command((unsigned)a);
			break;
		case UI_EVENT_DISMISS:
			notify_dismiss(a);
			break;
		case UI_EVENT_DISMISS_ALL:
			notify_dismiss_all();
			break;
		case UI_EVENT_TIME_SET:
		case UI_EVENT_DATE_SET:
			action_set_clock(e.kind, a);
			present_clock_soon();
			break;
		case UI_EVENT_SETTING_VALUE:
			action_setting_value(a, e.arg);
			break;
		case UI_EVENT_CALC:
			calc_key(a);
			present_calc();
			break;
		case UI_EVENT_GAME:
			game_move(a, now);
			break;
		case UI_EVENT_AGENDA_DAY:
			present_agenda_day((uint32_t)a);
			break;
		case UI_EVENT_AGENDA_EDIT:
		case UI_EVENT_AGENDA_DELETE:
			agenda_edited(&e);
			break;
		case UI_EVENT_WORKOUT:
			if (have_hub)
				steps_poll();
			if (a)
				workout_start(rtc_read());
			else
				workout_stop(rtc_read());
			present_workout();
			break;
		case UI_EVENT_SNOOZE:
			notify_snooze(a, rtc_read() + (e.alarm.hour * 60 + e.alarm.minute) * 60);
			break;
		case UI_EVENT_BRIGHTNESS:
			if (a >= 10 && a <= 100) {
				setting_set(SETTING_BRIGHTNESS, a);
				power_set_brightness();
				present_settings();
			}
			break;
		default:
			clockapps_event(&e, now);
			break;
		}
	}
}

void app_after_events(uint32_t now)
{
	if (power_awake())
		clockapps_refresh(now);
	if (game_tick(now) && have_ui)
		present_game();
	/* The game's board is saved when its app closes or the watch
	 * sleeps, not on every move. */
	bool diamonds = have_ui && ui_app_open() == UI_APP_DIAMONDS;
	if (was_diamonds && !diamonds)
		game_save();
	was_diamonds = diamonds;
}

void app_console_settings(void)
{
	if (console_settings) {
		console_settings = false;
		if (have_display)
			power_set_brightness();
		if (have_ui)
			present_settings();
	}
}

void app_power_changed(enum power_change change)
{
	switch (change) {
	case POWER_SLEPT:
		/* Before this pass idles: the watch can go straight into a
		 * long cluster sleep, with no pass to turn it on until then. */
		if (have_hub)
			app_tilt();
#ifdef HAVE_COMPASS
		if (have_ui)
			compass_app_sleep();
#endif
		game_save();
		if (have_touch)
			touch_sleep(true, setting_get(SETTING_TAP));
		crown_sleep(true);
		frame_sleep();
		bt_host_set_awake(false);
		break;
	case POWER_WOKE:
		stats_woke(time_ms());
		if (have_touch)
			touch_sleep(false, true);
		crown_sleep(false);
		frame_wake();
		bt_host_set_awake(true);
		usb_retry_soon();
		present_clock_soon();
		/* The panel wakes at the brightness it slept with, and the app
		 * may have closed while asleep. */
		if (was_lit && have_display)
			power_set_brightness();
		was_lit = false;
		break;
	case POWER_NONE:
		break;
	}
}

/* A turn of the crown scrolls what is on show, or steps the value it
 * has there, and keeps the screen on. Counts that scroll a list toward
 * its end are negative, and those step a value up. On the notifications
 * the steps are pages instead, toward the older ones if positive. */
void app_crown(uint32_t now)
{
	int32_t counts = crown_poll();
	if (counts)
		power_on_wrist("crown", now);
	if (!counts || !have_ui || !power_awake())
		return;
	power_activity(now);
	int steps;
	if (stack_panel() == UI_PANEL_LEFT) {
		unsigned at_end = ui_notes_edges() & (counts < 0 ? UI_NOTES_BOTTOM : UI_NOTES_TOP);
		steps = -crown_page(&crown_notes, counts, at_end, now);
		if (crown_page_locked(&crown_notes, now) && !steps)
			return;
	} else {
		steps = -crown_steps(&crown, counts, now);
	}
	stack_scroll(counts * CROWN_PX, steps);
}

/* Settings' hands page: both hands at 12 while it is on show awake, to
 * be turned there. */
void app_hands_calibrate(bool on)
{
	hands_cal_wanted = on;
}

/* Hands over the screen show the time on the watchface and asleep, and
 * take a pose off what is on show for everything else. */
void app_hands(uint32_t now)
{
	if (!board->hands)
		return;
	bool awake = have_ui && power_awake();
	struct handpose_view v = {
		.awake = awake,
		.calibrate = hands_cal_wanted,
		.modal = awake && ui_modal(),
		.panel = stack_panel(),
		.app = awake ? ui_app_open() : -1,
	};
	if (!handpose_step(&hands, handpose_want(&v, hands.cur), now))
		return;
	if (hands.cur.owner == HANDS_TIME)
		hands_aside(false);
	else
		hands_move(hands.cur.minute, hands.cur.hour);
}

/* The battery driver is polled from the charger task, which only runs
 * on a wake once its 500 ms are up. A driver deadline before that would
 * wake the watch again and again with nothing polling it. */
static uint32_t batt_wake_ms(uint32_t now)
{
	uint32_t next = batt_next_ms(), task = sched_left_ms(&charger_task, now);
	return next < task ? task : next;
}

bool app_probing(void)
{
	return probing;
}

bool app_key_down(void)
{
	return key_state.down;
}

static uint32_t probe_next_ms(uint32_t now)
{
	if (probing)
		return off_wrist_probe_wait_ms(probe_t, now);
	if (!have_hub)
		return UINT32_MAX;
	struct off_wrist_probe p = probe_state(now);
	return off_wrist_probe_next_ms(&p, now);
}

/* The time asleep until something here has work to do. The battery
 * driver's deadline is for safety: the charge limits on the dock, an
 * empty battery off it. */
uint32_t app_next_ms(const char **why)
{
	uint32_t now = time_ms();
	uint32_t next[] = {
#ifdef ASLEEP_STATS
		stats_next_ms(),
#endif
		clockapps_next_ms(now),
		have_touch ? touch_next_ms() : UINT32_MAX,
		usb_next_ms(),
		emmc_next_ms(),
		batt_wake_ms(now),
		power_next_ms(),
		sched_next_ms(now),
		events_next_ms(now),
		have_heart_rate && !hub_has_passive() ? hrlog_next_ms(now, rtc_read(), hr_interval()) : UINT32_MAX,
		power_off_wrist_next_ms(now),
		probe_next_ms(now),
		setting_get(SETTING_OFF_WRIST) ? wear_next_ms() : UINT32_MAX,
		power_policy_key_next_ms(&key_state),
	}, min = UINT32_MAX;
	static const char *const names[] = {
#ifdef ASLEEP_STATS
		"stats",
#endif
		"clock apps", "touch",      "usb",       "emmc",        "battery", "screen", NULL,
		"events",     "heart rate", "off-wrist", "accel probe", "wear",    "key",
	};
	_Static_assert(ARRAY_SIZE(names) == ARRAY_SIZE(next), "a name for each deadline");
	*why = "nothing";
	for (unsigned i = 0; i < ARRAY_SIZE(next); i++)
		if (next[i] < min) {
			min = next[i];
			*why = names[i] ? names[i] : sched_next_name();
		}
	return min;
}

/* Awake, the time until something here has work to do that no
 * interrupt brings. */
uint32_t app_awake_next_ms(void)
{
	uint32_t now = time_ms();
	const char *why;
	uint32_t next[] = {
		app_next_ms(&why),
		stats_awake_next_ms(now),
		present_clock_next_ms(now),
		clockapps_awake_next_ms(now),
		have_haptics ? haptics_next_ms() : UINT32_MAX,
		game_next_ms(now),
		turning ? ACCEL_POLL_MS : UINT32_MAX,
		handpose_next_ms(&hands, now),
	}, min = UINT32_MAX;
	for (unsigned i = 0; i < ARRAY_SIZE(next); i++)
		if (next[i] < min)
			min = next[i];
	return min;
}
