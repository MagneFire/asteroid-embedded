/* What the UI shows of the rest of the firmware: each of these pushes
 * state that changed to the UI. */
#include <string.h>
#include "asteroid.h"
#include "board/drivers.h"
#include "app.h"
#include "ui/ui.h"
#include "ui/stack.h"
#include "ui/note_list.h"
#include "bt/bt.h"
#include "notify/notify.h"
#include "media/media.h"
#include "weather/weather.h"
#include "sensors/hub.h"
#include "sensors/steps.h"
#include "calc.h"
#include "game.h"
#include "agenda.h"
#include "civil.h"
#include "workout.h"
#include "hrlog.h"
#include "power.h"
#include "power_policy.h"
#include "present.h"
#include "settings.h"

static bool have_ui, have_haptics, have_hub;
static int32_t passkey = -1;
static bool low_warned;
static uint32_t agenda_seen, agenda_date, agenda_today, notify_seen, shown_seq, newest_seq,
	media_seen, weather_seen, weather_day, last_clock;

void present_init(const struct app_caps *caps)
{
	have_ui = caps->ui;
	have_haptics = caps->haptics;
	have_hub = caps->hub;
}

void present_calc(void)
{
	ui_set_calc(calc_get_shown(), strlen(calc_get_shown()), calc_get_length());
}

void present_game(void)
{
	ui_set_game(game_get_tiles(), game_get_score(), game_get_best(), game_is_over());
}

static unsigned agenda_rows(struct ui_agenda *out, uint32_t date)
{
	unsigned first,
		count = agenda_find_day(2000 + (date >> 9), date >> 5 & 15, date & 31, &first);
	for (unsigned i = 0; i < count; i++) {
		const struct agenda_event *e = agenda_get(first + i);
		out[i] = (struct ui_agenda){ (int16_t)(first + i), e->start, e->end, "" };
		memcpy(out[i].title, e->title, UI_AGENDA_TITLE);
	}
	return count;
}

static uint32_t today_date(void)
{
	struct civil c;
	civil_from_epoch(rtc_read(), &c);
	return (c.year - 2000) << 9 | c.month << 5 | c.day;
}

/* After a change: the events of the day the app shows and today's. */
void present_agenda(void)
{
	_Static_assert(AGENDA_TITLE == UI_AGENDA_TITLE, "agenda title");
	struct ui_agenda rows[AGENDA_EVENTS];
	agenda_seen = agenda_get_serial();
	if (!have_ui)
		return;
	ui_set_agenda(rows, agenda_rows(rows, agenda_date));
	agenda_today = today_date();
	ui_set_today(rows, agenda_rows(rows, agenda_today));
}

/* The day as (year - 2000) << 9 | month << 5 | day. */
void present_agenda_day(uint32_t date)
{
	agenda_date = date;
	present_agenda();
}

void present_activity(void)
{
	uint32_t days[7];
	for (unsigned i = 0; i < ARRAY_SIZE(days); i++)
		days[i] = have_hub ? steps_get_day(ARRAY_SIZE(days) - 1 - i) : 0;
	struct activity today = have_hub ? steps_get_activity_today() : (struct activity){ 0 };
	ui_set_activity(days[6], setting_get(SETTING_STEP_GOAL) * STEP_GOAL_UNIT, today.distance_m,
			today.kcal, have_hub ? steps_get_floors_today() : 0, days,
			ARRAY_SIZE(days));
}

void present_workout(void)
{
	struct workout none = { 0 }, now;
	bool running = workout_is_running();
	if (running)
		now = workout_get_now(rtc_read());
	const struct workout *w = running             ? &now :
				  workout_get_past(0) ? workout_get_past(0) :
							&none;
	ui_set_workout(running, w->start, w->seconds, w->steps, w->distance_m, w->kcal, w->avg_bpm,
		       w->max_bpm);
	hub_workout(running, w->seconds, w->distance_m, w->kcal);
}

void present_heart_log(void)
{
	static uint32_t times[HRLOG_SAMPLES];
	static uint16_t positions[HRLOG_SAMPLES];
	static uint8_t bpm[HRLOG_SAMPLES];
	uint32_t rtc = rtc_read();
	unsigned n =
		hrlog_get(rtc > SECS_PER_DAY ? rtc - SECS_PER_DAY : 0, times, bpm, HRLOG_SAMPLES);
	for (unsigned i = 0; i < n; i++)
		positions[i] = times[i] > rtc ?
				       1000 :
				       (uint16_t)(1000 - (rtc - times[i]) * 1000 / SECS_PER_DAY);
	ui_set_heart_log(positions, bpm, n);
}

static void show_face(void)
{
	ui_set_face(&(const struct ui_face){ .watchface = setting_get(SETTING_WATCHFACE),
					     .nightstand_setting = setting_get(SETTING_NIGHTSTAND),
					     .nightstand = power_is_nightstand() });
}

void present_settings(void)
{
	int tilt = setting_get(SETTING_TILT);
	struct ui_settings u = {
		.brightness = setting_get(SETTING_BRIGHTNESS),
		.nightstand_brightness = setting_get(SETTING_NIGHTSTAND_BRIGHTNESS),
		.nightstand_delay = setting_get(SETTING_NIGHTSTAND_DELAY),
		.burn_in = setting_get(SETTING_BURN_IN),
		.bluetooth = setting_get(SETTING_BLUETOOTH),
		.vibration = setting_get(SETTING_VIBRATION),
		.aod = setting_get(SETTING_AOD),
		.clock12 = setting_get(SETTING_CLOCK12),
		.tilt = tilt == TILT_LIGHT && !power_has_tilt_light() ? TILT_FACE : tilt,
		.tap = setting_get(SETTING_TAP),
		.fahrenheit = setting_get(SETTING_FAHRENHEIT),
		.nightstand_aod = setting_get(SETTING_NIGHTSTAND_AOD),
		.nightstand_rotate = setting_get(SETTING_NIGHTSTAND_ROTATE),
		.auto_brightness = setting_get(SETTING_AUTO_BRIGHTNESS),
		.height_cm = setting_get(SETTING_HEIGHT),
		.weight_kg = setting_get(SETTING_WEIGHT),
		.hr_interval = setting_get(SETTING_HR_INTERVAL),
		.age = setting_get(SETTING_AGE),
		.male = setting_get(SETTING_MALE),
		.tilt_light_color = setting_get(SETTING_TILT_LIGHT_COLOR),
		.off_wrist = setting_get(SETTING_OFF_WRIST),
		.quick_hidden = setting_get(SETTING_QUICK_HIDDEN),
		.quick_anim = setting_get(SETTING_QUICK_ANIM),
		.cinema = power_is_cinema_on(),
	};
	ui_set_settings(&u);
	present_activity();
	int layout = setting_get(SETTING_LAUNCHER);
	if (!ui_has_layout(layout))
		layout = 0;
	ui_set_launcher(layout);
	stack_set_launcher(layout);
	show_face();
}

static void vibrate(const char *how)
{
	static const uint16_t normal[] = { 200 }, strong[] = { 250, 150, 250 },
			      ringtone[] = { 600, 400, 600, 400, 600, 400, 600 };
	if (!strcmp(how, "none"))
		return;
	if (!strcmp(how, "normal"))
		haptics_play(normal, ARRAY_SIZE(normal));
	else if (!strcmp(how, "ringtone"))
		haptics_play(ringtone, ARRAY_SIZE(ringtone));
	else
		haptics_play(strong, ARRAY_SIZE(strong));
}

static void show_weather(void)
{
	const struct weather *w = weather_get();
	int32_t ids[WEATHER_DAYS], lo[WEATHER_DAYS], hi[WEATHER_DAYS];
	uint32_t today = rtc_read() / SECS_PER_DAY, day0 = w->time / SECS_PER_DAY;
	unsigned n = 0;
	for (uint32_t i = today >= day0 ? today - day0 : WEATHER_DAYS; i < w->days; i++, n++) {
		ids[n] = w->id[i];
		lo[n] = (int32_t)w->min[i] - 273;
		hi[n] = (int32_t)w->max[i] - 273;
	}
	ui_set_weather(w->city, strlen(w->city), n, ids, lo, hi);
}

static void present_notes(unsigned n)
{
	static struct note_list shown;
	uint32_t seq[NOTIFY_MAX];
	for (unsigned i = 0; i < n; i++)
		seq[i] = notify_get(i)->seq;
	struct note_op op;
	while (note_list_next(&shown, seq, n, &op)) {
		if (op.change == NOTE_CLEAR) {
			ui_clear_notifications();
		} else if (op.change == NOTE_REMOVE) {
			ui_remove_notification(op.row);
		} else {
			const struct notification *e = notify_get(op.index);
			ui_insert_notification(op.row, e->id, e->app, strlen(e->app), e->summary,
					       strlen(e->summary), e->body, strlen(e->body),
					       e->icon, strlen(e->icon), e->time);
		}
	}
}

void present_media(void)
{
	if (have_ui && media_take(&media_seen, power_is_awake())) {
		const struct media *m = media_get();
		ui_set_media(m->title, strlen(m->title), m->artist, strlen(m->artist), m->album,
			     strlen(m->album), m->playing, m->volume);
	}
}

/* A pairing code, a new notification or new media details. */
void present_events(uint32_t now)
{
	if (bt_get_passkey() != passkey) {
		passkey = bt_get_passkey();
		if (have_ui)
			ui_set_passkey(passkey);
		if (passkey >= 0 && !power_is_awake())
			power_wake("pairing");
		power_activity(now);
	}
	if (passkey >= 0 && power_is_awake())
		power_activity(now);
	if (notify_get_serial() != notify_seen) {
		notify_seen = notify_get_serial();
		unsigned count = notify_get_count();
		if (have_ui)
			stack_set_pending(count > 0);
		const struct notification *top = count ? notify_get(count - 1) : NULL;
		bool quiet = power_off_wrist_get_state() >= OFF_WRIST_IDLE || power_is_cinema_on();
		/* Quiet, nothing buzzes for a notification, so nothing cuts
		 * short an alarm's or a timer's buzz either. */
		if ((top ? top->seq : 0) != shown_seq && have_haptics && !quiet)
			haptics_play(NULL, 0);
		if (have_ui)
			present_notes(count);
		/* Quiet, a notification waits in the list, unseen,
		 * with no buzz or wake. */
		if (top && top->seq > newest_seq && quiet) {
			newest_seq = top->seq;
		} else if (top && top->seq > newest_seq) {
			newest_seq = top->seq;
			if (have_ui)
				ui_show_notification(top->id);
			if (have_haptics && setting_get(SETTING_VIBRATION))
				vibrate(top->vibrate);
			if (!power_is_awake())
				power_wake("notification");
			power_activity(now);
		}
		shown_seq = top ? top->seq : 0;
	}
	if (agenda_get_serial() != agenda_seen)
		present_agenda();
	present_media();
}

void present_weather(void)
{
	if (have_ui && weather_get_serial() != weather_seen) {
		weather_seen = weather_get_serial();
		show_weather();
	}
}

/* Once a second on screen, or at once after present_clock_soon. */
void present_clock(uint32_t now)
{
	if (have_ui && power_is_awake() && (!last_clock || now - last_clock >= 1000)) {
		last_clock = now;
		struct civil c;
		uint32_t rtc = rtc_read();
		civil_from_epoch(rtc, &c);
		ui_set_clock(c.hour, c.minute, c.second, c.weekday, c.day, c.month, c.year, rtc);
		if (rtc / SECS_PER_DAY != weather_day) {
			weather_day = rtc / SECS_PER_DAY;
			show_weather();
		}
		/* Only once shown, as the first frames do not wait for the
		 * store. */
		if (agenda_today && ((c.year - 2000) << 9 | c.month << 5 | c.day) != agenda_today)
			present_agenda();
		bool charging = batt_is_charging();
		ui_set_battery(batt_get_percent(), charging);
		if (power_policy_low_battery(&low_warned, batt_get_percent(), charging))
			ui_show_low_battery();
		else if (charging)
			ui_hide_low_battery();
		ui_set_connected(bt_host_is_connected());
		ui_set_bonded(bt_store_has_bond());
		static char addr_text[18];
		uint8_t addr[6];
		if (!addr_text[0] && !bt_addr_get(addr))
			snprintf(addr_text, sizeof addr_text, "%02X:%02X:%02X:%02X:%02X:%02X",
				 addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);
		ui_set_info(addr_text, time_s());
		if (have_hub && steps_poll()) {
			present_activity();
			if (workout_is_running())
				present_workout();
		}
		power_tick();
		show_face();
	}
}

void present_clock_soon(void)
{
	last_clock = 0;
}

uint32_t present_clock_get_next_ms(uint32_t now)
{
	if (!have_ui)
		return UINT32_MAX;
	return last_clock ? ms_left(last_clock, 1000, now) : 1;
}
