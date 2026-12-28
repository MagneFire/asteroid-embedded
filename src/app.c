/* What the watch does between its drivers and the UI: UI actions, the
 * inputs that wake it, the apps that keep it awake and what follows a
 * sleep or wake. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "usb/usb.h"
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
#include "sensors/service.h"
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
#include "civil.h"
#include "events.h"
#include "handpose.h"
#include "settings.h"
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

static bool steps_awake, was_lit, was_diamonds, wake_touch, down_seen, turning, was_measuring;
static struct key_state key_state;
static uint32_t shown_bpm, down_t, measure_t;
static unsigned seen_readings;
static int down_x, down_y, last_x, last_y;
/* For the gesture line: how the reports and the passes kept up while the
 * finger was down, to tell a stall in the touch reports from one in the
 * main loop. */
static uint32_t drag_errors, drag_reports, drag_down_t, drag_last_t, drag_gap_ms, drag_gap_at,
	drag_burst, drag_pass_us, drag_woke_ms;
static const char *drag_pass_part;
static bool drag_silent;
static struct orient orient;
static bool probing, bt_low, bt_deep, cinema_shown, brightness_due, touch_wakes;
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
	frame_app_colors(ui_get_app_colors(app, &c) ? &c : NULL);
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

static bool is_tap_to_wake_enabled(void)
{
	return setting_get(SETTING_TAP) && !power_is_cinema_on();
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
	usb_cable(batt_is_on_usb());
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
	sched_after(&steps_task, now, steps_get_next_ms());
	return false;
}

/* Asleep, the counts the hub sent are taken in on the next wake, so the
 * midnight task finds none left over; on screen present_clock polls.
 * Midnight is worked out again each time, for a clock set either way. */
static bool steps_asleep_run(uint32_t now)
{
	if (!power_is_awake()) {
		if (have_hub && steps_poll() && have_ui)
			present_activity();
		sched_after(&steps_task, now, steps_get_next_ms());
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
	uint32_t left = SECS_PER_DAY - rtc_read() % SECS_PER_DAY;
	return (left > 60 ? left - 60 : left + SECS_PER_DAY - 60) * 1000;
}

static bool steps_flush_run(uint32_t now)
{
	if (have_hub && !power_is_awake())
		hub_flush_steps();
	sched_after(&steps_flush_task, now, steps_flush_next_ms());
	return false;
}

static void tasks_init(uint32_t now)
{
	static const struct {
		struct sched_task *task;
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
		list[i].task->name = list[i].name;
		list[i].task->run = list[i].run;
		list[i].task->lazy = true;
		sched_add(list[i].task);
		sched_at(list[i].task, now);
	}
	start_task.name = "start";
	start_task.run = start_run;
	sched_add(&start_task);
	sched_after(&start_task, now, BT_START_MS);
	steps_task.name = "steps";
	steps_task.run = steps_run;
	sched_add(&steps_task);
	sched_after(&steps_task, now, steps_get_next_ms());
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

/* The heart rate measured in the background, which off the wrist or on
 * the charger would find nothing. */
static bool hr_background(void)
{
	return have_heart_rate && power_off_wrist_get_state() == OFF_WRIST_ACTIVE &&
	       !batt_has_cable();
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
		.state = power_off_wrist_get_state(),
		.allowed = !power_is_awake() && !power_is_display_lent() && !batt_has_cable() &&
			   setting_get(SETTING_OFF_WRIST) && hub_has_accel_asleep() &&
			   !power_off_wrist_is_hw_off(now) && !power_off_wrist_is_held_by_workout(),
		.ambient = power_is_ambient(),
		.timed = bt_is_running() || hr_interval() > 0,
		/* A wear sensor apart from the hub is read only on a pass,
		 * so it notices nothing by itself. */
		.sparse = setting_get(SETTING_TILT) == TILT_OFF && hub_get_on_wrist() < 0,
		.idle_ms = power_off_wrist_get_idle_ms(now),
		.next_state_ms = power_off_wrist_get_next_ms(now),
		.minute = rtc_read() / 60,
		.last_minute = probe_minute,
		.last_t = probe_t,
	};
}

static void probe_end(void)
{
	probing = false;
	sensors_want(SENSOR_ACCEL, SENSOR_USER_STILL, false);
}

/* Asleep, one accelerometer sample tells a watch that was put down from
 * one that moved (see off_wrist_probe_is_due). A hub that answers at once
 * gives it in the same pass; a slower one is polled until
 * off_wrist_probe_is_expired. */
static void probe(uint32_t now)
{
	struct off_wrist_probe p = probe_state(now);
	if (probing && !p.allowed) {
		probe_end();
		return;
	}
	if (!probing) {
		if (!off_wrist_probe_is_due(&p, now))
			return;
		probing = true;
		probe_t = now;
		probe_minute = p.minute;
		sensors_want(SENSOR_ACCEL, SENSOR_USER_STILL, true);
	}
	int16_t v[3];
	bool got = hub_take_accel(v);
	if (got)
		power_off_wrist_accel(v, now);
	bool expired = !got && off_wrist_probe_is_expired(probe_t, now);
	if (expired)
		power_off_wrist_no_accel();
	if (got || expired)
		probe_end();
}

/* Off the wrist the radio advertises and keeps the link slowly, and on
 * a shelf it is off, unless a computer uses the watch over it. */
static void off_wrist_pass(uint32_t now)
{
	if (have_hub) {
		power_off_wrist_steps(steps_get_activity().steps, now);
		bool on = setting_get(SETTING_OFF_WRIST);
		wear_set_enabled(on);
		if (on)
			wear_poll();
		power_off_wrist_hw(wear_get_on_wrist(), now);
		probe(now);
	}
	/* It only goes idle once a sample that was started has come in. */
	enum off_wrist_state wrist = power_off_wrist_get_state();
	if (!probing || wrist != OFF_WRIST_ACTIVE)
		wrist = power_off_wrist_step(now);
	if (bt_gatt_is_active())
		wrist = OFF_WRIST_ACTIVE;
	if ((wrist >= OFF_WRIST_IDLE) != bt_low) {
		bt_low = !bt_low;
		bt_host_set_low_power(bt_low);
	}
	/* Not in the middle of pairing, or the code on the screen would
	 * lead nowhere. */
	if ((wrist == OFF_WRIST_DEEP) != bt_deep &&
	    !(wrist == OFF_WRIST_DEEP && bt_get_passkey() >= 0)) {
		bt_deep = !bt_deep;
		action_bluetooth_off_wrist(bt_deep, now);
	}
}

void app_sensors(uint32_t now)
{
	if (have_hub) {
		hub_poll();
		sensors_tilt_poll(now);
		bool tilted = hub_take_tilt();
		if (tilted)
			power_off_wrist_tilt(now);
		off_wrist_pass(now);
		if (tilted && !power_is_awake() && !power_is_cinema_on()) {
			int tilt = setting_get(SETTING_TILT);
			if (tilt == TILT_WAKE)
				power_wake("tilt");
			else if (tilt == TILT_FACE || tilt == TILT_LIGHT)
				power_peek("tilt", tilt == TILT_LIGHT);
		}
		if (steps_awake && !power_is_awake())
			steps_save();
		steps_awake = power_is_awake();
		/* The heart rate sensor runs while the Heart Rate app is on
		 * screen; until its second reading the screen stays on, as
		 * asteroid-hrm keeps the display from blanking until it has
		 * a previous rate. */
		bool measure = have_ui && power_is_awake() &&
			       ui_get_open_app() == UI_APP_HEART_RATE;
		struct heart_pass hp = {
			.present = have_heart_rate,
			.measure = measure,
			.workout = have_heart_rate && workout_is_running(),
			.interval_min = hr_interval(),
			.grew = have_ui ? present_heart_log : NULL,
		};
		sensors_heart(now, &hp);
		if (hp.bare)
			power_off_wrist_no_contact(now);
		sensors_heart_apply(&hp);
		uint32_t bpm = hp.bpm;
		unsigned readings = hp.readings;
		sensors_gps_poll(workout_is_running());
		workout_poll();
		if (readings > seen_readings && bpm)
			workout_heart_rate(bpm);
		seen_readings = readings;
		if (bpm != shown_bpm) {
			ui_set_heart_rate(shown_bpm = bpm);
			if (workout_is_running())
				present_workout();
		}
		if (measure && !was_measuring)
			measure_t = now;
		was_measuring = measure;
		if (measure && readings < 2 && now - measure_t < HR_HOLD_MS)
			power_activity(now);
#ifdef HAVE_COMPASS
		compass_app_pass(have_ui && power_is_awake() && !power_is_display_lent() &&
					 ui_get_open_app() == UI_APP_COMPASS,
				 now);
#endif
		/* In nightstand mode the screen turns with the watch, as
		 * the launcher's OrientationSensor turns it, the sensor on
		 * while the screen is; the always-on face keeps the turn. */
		bool turn = have_ui && setting_get(SETTING_NIGHTSTAND_ROTATE) &&
			    power_is_nightstand();
		turning = turn && power_is_awake();
		sensors_want(SENSOR_ACCEL, SENSOR_USER_APP, turning);
		int16_t g[3];
		if (turning && hub_take_accel(g))
			orient_update(&orient, g, now);
		if (!turn)
			orient_reset(&orient);
		rotation_set(orient.angle, now);
	} else {
		off_wrist_pass(now);
	}
}

void app_flashlight(uint32_t now)
{
	/* The Flashlight app keeps the screen on and, while its light
	 * is on, at full brightness, as asteroid-flashlight sets the
	 * maximum brightness and puts the setting back when it ends.
	 * As a page of the strip it keeps it on only while lit. */
	bool flashlight = have_ui && ui_get_open_app() == UI_APP_FLASHLIGHT;
	bool lit = flashlight && ui_is_flashlight_on();
	if (flashlight && (lit || ui_has_panel(UI_PANEL_BOTTOM)) && power_is_awake())
		power_activity(now);
	if (lit != was_lit && power_is_awake()) {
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
			if (power_is_awake()) {
				power_request(true);
			} else {
				palm = true;
				wake_touch = false;
				power_wake_cancel(wake_by_touch);
			}
			continue;
		}
		if (t.event == TOUCH_DOWN)
			power_off_wrist_activity("touch", now);
		const struct touch_input input = { .awake = power_is_awake(),
						   .tap_wakes = is_tap_to_wake_enabled(),
						   .down = t.event == TOUCH_DOWN,
						   .up = t.event == TOUCH_UP };
		enum touch_use use = power_policy_touch(&wake_touch, &input);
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
			ui_set_touch_ms(t.reported_t);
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
			drag_down_t = drag_last_t = t.reported_t;
			drag_silent = false;
		} else if (down_seen && t.reported_t - drag_last_t > drag_gap_ms) {
			drag_gap_ms = t.reported_t - drag_last_t;
			drag_gap_at = drag_last_t - drag_down_t;
		}
		drag_reports++;
		drag_last_t = t.reported_t;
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
				g, down_x, down_y, t.x, t.y, t.reported_t - drag_down_t,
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
	if (!drag_silent && (int32_t)(now - drag_last_t) >= 1000) {
		drag_silent = true;
		log_printf(
			"gesture: no touch report for 1 s while down, %lu reports, slowest pass %lu us (%s)\n",
			drag_reports, drag_pass_us, drag_pass_part ? drag_pass_part : "-");
	}
}

void app_cable(uint32_t now)
{
	static bool plugged, attached;
	bool irq = batt_take_cable_irq(), cable = batt_has_cable();
	power_nightstand_step(cable, now);
	if (power_policy_take_attached(&attached, cable || batt_is_charging()))
		power_set_cinema(false);
	if (irq && cable) {
		log_printf(plugged ? "usb: cable seen again\n" : "usb: cable plugged in\n");
		usb_retry_soon();
		usb_cable(batt_is_on_usb());
	}
	if (power_policy_cable(&plugged,
			       &(const struct cable_input){ .irq = irq, .cable = cable })) {
		power_off_wrist_activity("cable", now);
		power_charger_plugged(now);
	}
}

static void key_pressed(uint32_t now)
{
	const char *name = power_read_key_name();
	if (name)
		log_printf("key: %s\n", name);
	power_off_wrist_activity("key", now);
	if (power_is_awake())
		power_request(true);
	else
		power_wake("key");
}

void app_key(uint32_t now, bool irq, uint32_t edge_t)
{
	/* The pass can have begun long before the key is read. */
	const struct key_input input = {
		.down = power_key_is_down(), .irq = irq, .awake = power_is_awake(), .edge_t = edge_t
	};
	uint32_t read_ms = time_ms();
	switch (power_policy_key(&key_state, &input, read_ms)) {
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
	media_poll(now);
	if (clockapps_tick(now) && !power_is_awake())
		power_wake("alarm");
	if (clockapps_is_ringing())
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
			if (a >= UI_MEDIA_VOLUME_SET)
				media_volume((unsigned)(a - UI_MEDIA_VOLUME_SET));
			else
				media_command((unsigned)a);
			break;
		case UI_EVENT_CROWN_TICK:
			if (have_haptics && setting_get(SETTING_VIBRATION) && !power_is_cinema_on())
				haptics_play_tick();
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
	if (power_is_awake())
		clockapps_refresh(now);
	if (game_tick(now) && have_ui)
		present_game();
	/* The game's board is saved when its app closes or the watch
	 * sleeps, not on every move. */
	bool diamonds = have_ui && ui_get_open_app() == UI_APP_DIAMONDS;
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

/* Asleep the brightness waits for the wake, as the panel sleeps too. */
void app_cinema(void)
{
	if (power_is_cinema_on() == cinema_shown)
		return;
	cinema_shown = !cinema_shown;
	if (!power_is_awake())
		brightness_due = true;
	else if (!was_lit && have_display)
		power_set_brightness();
	if (have_ui)
		present_settings();
}

static void touch_sleep(void)
{
	touch_wakes = is_tap_to_wake_enabled();
	if (have_touch)
		touch_suspend(touch_wakes);
}

/* A controller that was off has to start again before it can wait for a tap. */
static void touch_follow(void)
{
	if (!have_touch || power_is_awake() || power_is_display_lent() ||
	    is_tap_to_wake_enabled() == touch_wakes)
		return;
	touch_resume();
	touch_sleep();
}

void app_power_changed(enum power_change change)
{
	switch (change) {
	case POWER_SLEPT:
		/* Before this pass idles: the watch can go straight into a
		 * long cluster sleep, with no pass to turn it on until then. */
		if (have_hub)
			sensors_tilt_poll(time_ms());
#ifdef HAVE_COMPASS
		if (have_ui)
			compass_app_on_sleep();
#endif
		game_save();
		touch_sleep();
		crown_set_asleep(true);
		frame_on_sleep();
		bt_host_set_awake(false);
		break;
	case POWER_WOKE:
		stats_woke(time_ms());
		if (have_touch)
			touch_resume();
		crown_set_asleep(false);
		frame_wake();
		bt_host_set_awake(true);
		usb_retry_soon();
		present_media();
		present_clock_soon();
		/* The panel wakes at the brightness it slept with, and the app
		 * may have closed while asleep. */
		if ((was_lit || brightness_due) && have_display)
			power_set_brightness();
		was_lit = brightness_due = false;
		break;
	case POWER_NONE:
		touch_follow();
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
		power_off_wrist_activity("crown", now);
	if (!counts || !have_ui || !power_is_awake())
		return;
	power_activity(now);
	int steps;
	if (stack_get_panel() == UI_PANEL_LEFT) {
		unsigned at_end = ui_get_notes_edges() &
				  (counts < 0 ? UI_NOTES_BOTTOM : UI_NOTES_TOP);
		steps = -crown_page(&crown_notes, counts, at_end, now);
		if (crown_page_is_locked(&crown_notes, now) && !steps)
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

/* Hands show the time, the stopwatch or timer, or a pose off what is on show. */
void app_hands(uint32_t now)
{
	if (!board->hands)
		return;
	bool awake = have_ui && power_is_awake();
	struct handpose_view v = {
		.awake = awake,
		.calibrate = hands_cal_wanted,
		.modal = awake && ui_is_modal(),
		.panel = stack_get_panel(),
		.app = awake ? ui_get_open_app() : -1,
	};
	v.stopwatch_ms = clockapps_get_stopwatch_ms(now);
	v.timer_ms = clockapps_get_timer_ms(now, &v.timer_set_ms);
	if (!handpose_step(&hands, handpose_calc_wanted(&v, hands.cur), now))
		return;
	if (hands.cur.owner == HANDS_TIME)
		hands_aside(false);
	else
		hands_move(hands.cur.minute, hands.cur.hour, 0);
}

/* The battery driver is polled from the charger task, which only runs
 * on a wake once its 500 ms are up. A driver deadline before that would
 * wake the watch again and again with nothing polling it. */
static uint32_t batt_wake_ms(uint32_t now)
{
	uint32_t next = batt_get_next_ms(), task = sched_get_left_ms(&charger_task, now);
	return next < task ? task : next;
}

bool app_is_probing(void)
{
	return probing;
}

bool app_is_key_down(void)
{
	return key_state.down;
}

static uint32_t probe_next_ms(uint32_t now)
{
	if (probing)
		return off_wrist_probe_get_wait_ms(probe_t, now);
	if (!have_hub)
		return UINT32_MAX;
	struct off_wrist_probe p = probe_state(now);
	return off_wrist_probe_get_next_ms(&p, now);
}

/* The time asleep until something here has work to do. The battery
 * driver's deadline is for safety: the charge limits on the dock, an
 * empty battery off it. */
uint32_t app_get_next_ms(const char **why)
{
	uint32_t now = time_ms();
	uint32_t next[] = {
#ifdef ASLEEP_STATS
		stats_get_next_ms(),
#endif
		clockapps_get_next_ms(now),
		have_touch ? touch_get_next_ms() : UINT32_MAX,
		usb_get_next_ms(),
		emmc_get_next_ms(),
		batt_wake_ms(now),
		power_get_next_ms(),
		sched_get_next_ms(now),
		events_get_next_ms(now),
		have_heart_rate && !hub_has_passive() ? hrlog_get_next_ms(now, rtc_read(), hr_interval()) : UINT32_MAX,
		probing ? UINT32_MAX : power_off_wrist_get_next_ms(now),
		probe_next_ms(now),
		setting_get(SETTING_OFF_WRIST) ? wear_get_next_ms() : UINT32_MAX,
		power_policy_key_get_next_ms(&key_state),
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
			*why = names[i] ? names[i] : sched_get_next_name();
		}
	return min;
}

/* Awake, the time until something here has work to do that no
 * interrupt brings. */
uint32_t app_get_awake_next_ms(void)
{
	uint32_t now = time_ms();
	const char *why;
	uint32_t next[] = {
		app_get_next_ms(&why),
		stats_get_awake_next_ms(now),
		present_clock_get_next_ms(now),
		clockapps_get_awake_next_ms(now),
		have_haptics ? haptics_get_next_ms() : UINT32_MAX,
		media_get_next_ms(now),
		game_get_next_ms(now),
		turning ? ACCEL_POLL_MS : UINT32_MAX,
		handpose_get_next_ms(&hands, now),
	}, min = UINT32_MAX;
	for (unsigned i = 0; i < ARRAY_SIZE(next); i++)
		if (next[i] < min)
			min = next[i];
	return min;
}
