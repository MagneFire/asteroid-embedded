/* Nightstand mode is in effect while the watch is on its charger and
 * for the nightstand delay after it comes off, as asteroid-launcher's
 * nightstandDelayTimer keeps it, so a loose cable does not end it.
 *
 * The always-on face: shown while asleep unless turned off, drawn on
 * the CPU so the GPU can stay off, with the panel in idle mode at 18 %
 * brightness, AsteroidOS's low power mode level on this watch, or at
 * the board's own backlight code, which follows the light sensor. Each minute it moves by a random amount against burn-in, as the launcher's
 * burnInProtectionManager moves the grid: up to the watchface's margin,
 * times 1, 1/2 or 1/4 for the high, medium and low levels, and the left
 * indicator by up to two and four fin widths. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "soc/mmu.h"
#include "usb/usb.h"
#include "app.h"
#include "console/console.h"
#include "frame.h"
#include "display/display.h"
#include "ui/ui.h"
#include "ui/stack.h"
#include "ui/rotation.h"
#include "gpu/paint.h"
#include "bt/bt.h"
#include "sensors/hub.h"
#include "brightness.h"
#include "screenshot/screenshot.h"
#include "civil.h"
#include "clockapps.h"
#include "workout.h"
#include "power.h"
#include "sched.h"
#include "settings.h"

/* How long the hub's own display takes to show after ambient mode is
 * set, as seen on catfish. */
#define HUB_SCREEN_MS 800
#define FIN_PX        6
/* Within the day and a half before the 32 kHz counter of minnow wraps. */
#define MAX_SLEEP_MS (24 * 3600 * 1000u)

static bool have_display, have_ui, have_hub;
static struct power_policy policy = { .awake = true };
static struct nightstand stand;
static struct charger_aod charger_aod;
static uint32_t charger_aod_limit_ms = CHARGER_AOD_MS;
static bool stand_attached;
static enum screen_state screen;
static uint32_t ambient_minute, asleep_t, asleep_ms, wakeups, hub_ambient_t, idle_us;
#if UI_LAYER_SIZE
static uint32_t *const layers = (uint32_t *)(uintptr_t)UI_LAYER_BASE;
#endif
static const char *wake_cause;
static bool lit_pending, lent, lit_shown, cinema;

static struct device_state device = { .awake = true, .screen = DEVICE_SCREEN_ON };

static void state_set(struct device_state s)
{
	bool slept = s.awake != device.awake;
	device = s;
	if (have_hub)
		hub_device_changed(s);
	if (slept)
		batt_set_asleep(!s.awake);
}

struct device_state device_get_state(void)
{
	return device;
}

static struct off_wrist wrist;
static enum off_wrist_state wrist_logged;
static enum off_wrist_state wrist_forced = OFF_WRIST_AUTO;
/* The wake came from the wearer, not from a notification or the like. */
static bool wake_worn = true;
static uint32_t probes, probe_timeouts;
static uint32_t wrist_idle_ms = OFF_WRIST_STILL_MS, wrist_deep_ms = OFF_WRIST_DEEP_MS;

void power_init(const struct app_caps *caps)
{
	have_display = caps->display;
	have_ui = caps->ui;
	have_hub = caps->hub;
	brightness_init(have_display);
	policy.last_activity_t = time_ms();
	off_wrist_init(&wrist, policy.last_activity_t);
	power_nightstand_step(batt_has_cable(), policy.last_activity_t);
}

void power_request(bool sleep)
{
	if (sleep)
		policy.sleep_request = true;
	else
		policy.wake_request = true;
}

void power_wake(const char *cause)
{
	if (!policy.wake_request)
		wake_cause = cause;
	policy.wake_request = true;
}

void power_wake_cancel(const char *cause)
{
	if (policy.wake_request && wake_cause == cause) {
		policy.wake_request = false;
		wake_cause = NULL;
	}
}

bool power_is_cinema_on(void)
{
	return cinema;
}

void power_set_cinema(bool enabled)
{
	if (enabled == cinema)
		return;
	cinema = enabled;
	log_printf("power: cinema mode %s\n", enabled ? "on" : "off");
	if (enabled)
		power_request(true);
}

/* The white screen lights the hub's own display or the hands from
 * behind, so it is the always-on face where there is neither. */
void power_peek(const char *cause, bool light)
{
	if (policy.awake)
		return;
	if (!policy.peeking)
		log_printf("peek: %s\n", cause);
	power_policy_peek(&policy, time_ms(), light && have_hub && power_has_tilt_light());
}

void power_activity(uint32_t now)
{
	policy.last_activity_t = now;
	frame_busy(now);
}

void power_lend_display(bool on)
{
	lent = on;
	struct device_state s = device;
	s.lent = on;
	state_set(s);
}

bool power_is_display_lent(void)
{
	return lent;
}

void power_keep_awake(bool on)
{
	policy.keep_awake = on;
}

/* As mce does. */
void power_charger_plugged(uint32_t now)
{
	power_policy_charger(&policy, now);
}

bool power_is_awake(void)
{
	return policy.awake;
}

static uint32_t nightstand_delay_ms(void)
{
	return (uint32_t)setting_get(SETTING_NIGHTSTAND_DELAY) * 1000;
}

void power_nightstand_step(bool cable, uint32_t now)
{
	stand_attached = nightstand_step(&stand, cable, now, nightstand_delay_ms());
}

bool power_is_nightstand(void)
{
	return setting_get(SETTING_NIGHTSTAND) && stand_attached;
}

enum off_wrist_state power_off_wrist_get_state(void)
{
	return wrist_forced != OFF_WRIST_AUTO ? wrist_forced : wrist.state;
}

bool power_off_wrist_is_hw_off(uint32_t now)
{
	return off_wrist_is_hw_off(&wrist, now);
}

bool power_off_wrist_is_held_by_workout(void)
{
	return off_wrist_is_held_by_workout(&wrist);
}

uint32_t power_off_wrist_get_idle_ms(uint32_t now)
{
	return now - wrist.idle_t;
}

static const char *wrist_cause(void)
{
	return wrist_forced != OFF_WRIST_AUTO || !wrist.cause ? "forced" : wrist.cause;
}

static void wrist_log(const char *cause)
{
	enum off_wrist_state now = power_off_wrist_get_state();
	if (now == wrist_logged)
		return;
	if (now == OFF_WRIST_ACTIVE)
		log_printf("power: on-wrist (%s)\n", cause);
	else
		log_printf("power: off-wrist%s (%s)\n", now == OFF_WRIST_DEEP ? " deep" : "",
			   wrist_cause());
	wrist_logged = now;
}

/* Without an accelerometer or a wear sensor nothing would tell a still
 * watch from one that is worn. */
static bool wrist_sensed(void)
{
	return have_hub && (hub_has_accel() || wear_is_present() || wrist.sensor_worn >= 0);
}

void power_off_wrist_activity(const char *cause, uint32_t now)
{
	if (policy.awake)
		wake_worn = true;
	off_wrist_activity(&wrist, now);
	wrist_log(cause);
}

void power_off_wrist_tilt(uint32_t now)
{
	if (policy.awake && off_wrist_is_wake_worn(&wrist, "tilt", now))
		wake_worn = true;
	off_wrist_motion(&wrist, now);
	wrist_log("tilt");
}

void power_off_wrist_steps(uint32_t steps, uint32_t now)
{
	off_wrist_steps(&wrist, steps, now);
	wrist_log("steps");
}

void power_off_wrist_accel(const int16_t v[3], uint32_t now)
{
	probes++;
	off_wrist_accel(&wrist, v, now);
	wrist_log("motion");
}

void power_off_wrist_no_accel(void)
{
	probe_timeouts++;
}

void power_off_wrist_hw(int on_wrist, uint32_t now)
{
	off_wrist_hw(&wrist, on_wrist, now);
	wrist_log("worn");
}

void power_off_wrist_no_contact(uint32_t now)
{
	off_wrist_no_contact(&wrist, now);
}

/* Awake for a notification or the like, the watch may still lie on a
 * desk. A cable plugged in counts before its wake does. */
static bool wrist_awake(void)
{
	return policy.charger_wake || (policy.awake && wake_worn);
}

/* What holds it active, NULL if nothing does. */
static const char *wrist_held(void)
{
	return wrist_forced == OFF_WRIST_ACTIVE     ? "forced" :
	       !setting_get(SETTING_OFF_WRIST)      ? "disabled" :
	       wrist_awake()                        ? "awake" :
	       !batt_has_cable() && !wrist_sensed() ? "no sensor" :
	       off_wrist_is_held_by_workout(&wrist) ? "workout" :
						      NULL;
}

static struct off_wrist_input wrist_input(void)
{
	return (struct off_wrist_input){ .enabled = setting_get(SETTING_OFF_WRIST),
					 .awake = wrist_awake(),
					 .charging = batt_has_cable(),
					 .idle_ms = wrist_idle_ms,
					 .deep_ms = wrist_deep_ms };
}

static enum off_wrist_state wrist_step(uint32_t now)
{
	const struct off_wrist_input input = wrist_input();
	bool unplugged = wrist.charging && !input.charging;
	wrist.steps_held = have_hub && hub_is_holding_steps();
	wrist.no_sensor = !wrist_sensed();
	wrist.usb_host = usb_has_host();
	wrist.workout = workout_is_running();
	off_wrist_step(&wrist, &input, now);
	if (off_wrist_take_ask_steps(&wrist))
		hub_flush_steps();
	const char *held = wrist_held();
	wrist_log(unplugged ? "unplugged" : held ? held : "worn");
	return power_off_wrist_get_state();
}

enum off_wrist_state power_off_wrist_step(uint32_t now)
{
	struct device_state s = device;
	s.wrist = (uint8_t)wrist_step(now);
	state_set(s);
	return s.wrist;
}

uint32_t power_off_wrist_get_next_ms(uint32_t now)
{
	if (wrist_forced != OFF_WRIST_AUTO)
		return UINT32_MAX;
	const struct off_wrist_input input = wrist_input();
	return off_wrist_get_next_ms(&wrist, &input, now);
}

void power_off_wrist_status(say_fn say)
{
	static const char *const names[] = { "active", "idle", "deep" };
	uint32_t now = time_ms();
	enum off_wrist_state state = power_off_wrist_get_state();
	bool off = state != OFF_WRIST_ACTIVE;
	const char *why = off ? wrist_cause() : wrist_held();
	say("off-wrist: %s%s%s%s, still %lu s (idle after %lu s, deep after %lu s)\n", names[state],
	    off ? " (" :
	    why ? ", held: " :
		  "",
	    why ? why : "", off ? ")" : "",
	    (int32_t)(now - wrist.still_t) < 0 ? 0 : (now - wrist.still_t) / 1000,
	    wrist_idle_ms / 1000, wrist_deep_ms / 1000);
	say("off-wrist: wear sensor %d, steps %lu, accel %d %d %d moved %lu/1000\n",
	    wrist.sensor_worn, wrist.have_steps ? wrist.steps : 0, wrist.last[0], wrist.last[1],
	    wrist.last[2], wrist.moved_pm);
	say("off-wrist: %lu accel samples, %lu timed out\n", probes, probe_timeouts);
	wear_status(say);
}

void power_off_wrist_force(enum off_wrist_state state)
{
	wrist_forced = state >= OFF_WRIST_ACTIVE && state <= OFF_WRIST_DEEP ? state :
									      OFF_WRIST_AUTO;
	wrist_log("console");
}

void power_off_wrist_timeouts(uint32_t idle_ms, uint32_t deep_ms)
{
	wrist_idle_ms = idle_ms;
	wrist_deep_ms = deep_ms;
}

/* An LCD panel does not burn in. */
static uint32_t charger_aod_ms(void)
{
	return board->panel.lcd ? UINT32_MAX : charger_aod_limit_ms;
}

void power_set_charger_aod_ms(uint32_t limit_ms)
{
	charger_aod_limit_ms = limit_ms;
}

static bool aod_wanted(bool nightstand)
{
	return power_policy_aod(&(const struct aod_input){
		.nightstand = nightstand,
		.nightstand_aod = setting_get(SETTING_NIGHTSTAND_AOD) && !charger_aod.expired,
		.aod = setting_get(SETTING_AOD),
		.suppressed = power_off_wrist_get_state() >= OFF_WRIST_IDLE || cinema,
	});
}

static enum screen_state screen_wanted(uint32_t now)
{
	if (!have_ui || lent)
		return SCREEN_OFF;
	return power_policy_screen(&(const struct screen_input){
		.aod = aod_wanted(power_is_nightstand()),
		.peeking = power_policy_is_peeking(&policy, now),
		.peek_light = policy.peek_light,
	});
}

void power_fade_in(uint32_t ms)
{
	brightness_fade_in(ms);
}

void power_ambient_redraw(void)
{
	ambient_minute = UINT32_MAX;
}

void power_fade_shown(uint32_t now)
{
	brightness_fade_shown(now);
}

void power_set_brightness(void)
{
	brightness_apply();
}

void power_light(uint32_t now, bool hold)
{
	brightness_pass(now, hold);
}

/* Awake, the time until the screen goes off, the light sensor's next
 * read or the fade's next step. */
static uint32_t awake_next_ms(uint32_t now)
{
	uint32_t next = power_policy_awake_get_next_ms(&policy, have_display, now),
		 light = brightness_get_next_ms(now);
	return light < next ? light : next;
}

void power_tick(void)
{
	brightness_tick();
}

static int burn_in_shift(uint32_t *seed, int range)
{
	*seed ^= *seed << 13;
	*seed ^= *seed >> 17;
	*seed ^= *seed << 5;
	return range ? (int)(*seed % (uint32_t)(2 * range + 1)) - range : 0;
}

/* Back to the normal panel state and brightness, for waking or for the
 * panel turning off. */
static void ambient_leave(void)
{
	ui_set_ambient(false);
	display_set_idle(false);
	power_set_brightness();
}

static void ambient_draw(void)
{
	brightness_aod_begin();
	struct civil c;
	uint32_t rtc = rtc_read();
	civil_from_epoch(rtc, &c);
	ambient_minute = rtc / 60;
	ui_set_clock(c.hour, c.minute, c.second, c.weekday, c.day, c.month, c.year, rtc);
	ui_set_battery(batt_get_percent(), batt_is_charging());
	bool nightstand = power_is_nightstand();
	ui_set_face(&(const struct ui_face){ .watchface = setting_get(SETTING_WATCHFACE),
					     .nightstand_setting = setting_get(SETTING_NIGHTSTAND),
					     .nightstand = nightstand });
	ui_tick();
	/* The digital face leaves 54 px (20 px in nightstand mode) around
	 * it, the classic one 14 px (24 px). */
	static const uint8_t level[] = { 0, 4, 2, 1 };
	uint32_t seed = rtc | 1;
	int b = board->panel.lcd ? 0 : setting_get(SETTING_BURN_IN), m = level[b < 4 ? b : 0];
	int range =
		(setting_get(SETTING_WATCHFACE) ? (nightstand ? 24 : 14) : (nightstand ? 20 : 54)) *
		m / 4;
	int dx = burn_in_shift(&seed, range), dy = burn_in_shift(&seed, range);
	int ix = m ? burn_in_shift(&seed, FIN_PX) + FIN_PX : 0,
	    iy = m ? burn_in_shift(&seed, 2 * FIN_PX) : 0;
#if UI_LAYER_SIZE
	uint32_t x, y, w, h, *buf = display_get_backbuffer();
	static const unsigned panels[] = { UI_PANEL_FACE, UI_PANEL_OVERLAY };
	for (unsigned i = 0; i < ARRAY_SIZE(panels); i++) {
		unsigned p = panels[i];
		if (ui_update(p, &x, &y, &w, &h)) {
			uint32_t *layer = layers + p * (UI_LAYER_STRIDE / 4);
			/* The GPU may have painted it: wait for that before the
			 * layer is scanned and copied, as frame_draw does. */
			paint_finish();
			paint_wait();
			stack_damage(p, x, y, w, h);
			for (uint32_t r = y; r < y + h; r++)
				dcache_clean_range(layer + r * fb.stride + x, w * 4);
		}
	}
	memset(buf, 0, fb.stride * fb.height * 4);
	ui_render(buf, fb.stride, dx, dy);
	stack_indicators_cpu(buf, fb.stride, ix, iy);
	rotation_buffer(buf, fb.stride);
	display_flip();
#else
	ui_set_shift(dx, dy);
	frame_ambient(ix, iy);
#endif
	brightness_aod_show(false);
}

/* The hub's own screen shows the time unless the main panel shows
 * something: awake, or the always-on face. */
static void screen_tell(enum screen_state want, uint32_t now)
{
	static bool normal = true;
	struct device_state s = device;
	s.screen = (uint8_t)power_policy_device_screen(policy.awake, want);
	state_set(s);
	bool covered = s.screen == DEVICE_SCREEN_ON || s.screen == DEVICE_SCREEN_AMBIENT;
	if (covered != normal) {
		normal = covered;
		if (!covered)
			hub_ambient_t = now;
	}
}

/* From the always-on face the white screen waits for the hub's display,
 * which was off, so the two show together. */
static bool lit_waits(enum screen_state want, uint32_t now)
{
	return want == SCREEN_LIT && screen == SCREEN_AMBIENT && hub_has_screen() &&
	       (int32_t)(now - hub_ambient_t) < HUB_SCREEN_MS;
}

/* The panel is on, the face goes up at its own brightness. */
static void ambient_enter(void)
{
	ui_set_ambient(true);
	ambient_draw();
	brightness_aod_show(true);
	display_set_idle(true);
}

static void light_fill(void)
{
	struct tilt_light lit = brightness_peek_tilt_light();
	uint32_t px = lit.red ? (uint32_t)lit.pixel << 16 : lit.pixel * 0x010101u,
		 *buf = display_get_backbuffer();
	for (uint32_t i = 0, n = fb.stride * fb.height; i < n; i++)
		buf[i] = px;
	display_flip();
}

/* The panel keeps the fill and its brightness through sleep in, which
 * the next wake would show at the normal brightness. */
static void lit_clear(void)
{
	memset(display_get_backbuffer(), 0, fb.stride * fb.height * 4);
	display_flip();
	power_set_brightness();
	lit_shown = false;
}

static uint32_t hub_screen_next_ms(uint32_t now)
{
	if (!lit_pending)
		return UINT32_MAX;
	uint32_t gone = now - hub_ambient_t;
	return gone >= HUB_SCREEN_MS ? 1 : HUB_SCREEN_MS - gone;
}

/* Asleep, from what the panel shows to what it should show. */
static void screen_set(enum screen_state to)
{
	static const char *const names[] = { [SCREEN_AMBIENT] = "always-on",
					     [SCREEN_LIT] = "backlight" };
	enum screen_state from = screen;
	if (to == from)
		return;
	cpu_clock_set_mode(CPU_CLOCK_FAST);
	if (to == SCREEN_OFF) {
		if (from == SCREEN_AMBIENT)
			ambient_leave();
		display_sleep();
	} else {
		/* The level goes in before sleep out, as the vendor sets it,
		 * so a panel that ramps to it does so out of sight. */
		if (to == SCREEN_LIT && from == SCREEN_OFF)
			display_set_brightness(brightness_peek_tilt_light().dbv);
		if (from == SCREEN_OFF)
			display_wake_hidden();
		if (to == SCREEN_AMBIENT) {
			lit_shown = false;
			ambient_enter();
		} else {
			light_fill();
			if (from == SCREEN_AMBIENT) {
				ui_set_ambient(false);
				display_set_idle(false);
				display_set_brightness(brightness_peek_tilt_light().dbv);
			}
			lit_shown = true;
		}
		if (from == SCREEN_OFF)
			display_show();
	}
	screen = to;
	if (from != SCREEN_OFF)
		log_printf("power: %s off\n", names[from]);
	if (to != SCREEN_OFF)
		log_printf("power: %s on\n", names[to]);
	cpu_clock_set_mode(CPU_CLOCK_SLOW);
}

/* Asleep, the end of a peek is a deadline, as is the limit of the face
 * on the charger for an OLED panel, and off the charger the end
 * of the nightstand delay is one if the normal setting differs from
 * what is on screen. */
uint32_t power_get_next_ms(void)
{
	if (policy.awake)
		return UINT32_MAX;
	uint32_t now = time_ms(), next = power_policy_peek_get_next_ms(&policy, now),
		 lux = brightness_get_next_ms(now);
	if (lux < next)
		next = lux;
	if ((screen == SCREEN_AMBIENT) != (have_ui && aod_wanted(false)) && !batt_has_cable()) {
		uint32_t stand_next = nightstand_get_next_ms(&stand, now, nightstand_delay_ms());
		if (stand_next < next)
			next = stand_next;
	}
	if (screen == SCREEN_AMBIENT) {
		uint32_t limit_next = charger_aod_get_next_ms(&charger_aod, now, charger_aod_ms());
		if (limit_next < next)
			next = limit_next;
	}
	return next;
}

enum power_change power_update(uint32_t *now_p)
{
	uint32_t now = *now_p;
	enum power_change change = POWER_NONE;
	if (!policy.awake)
		wakeups++;
	if (lent) {
		policy.wake_request = policy.charger_wake = policy.peeking = false;
		policy.sleep_request = policy.awake;
	}
	enum power_step step = power_policy_step(&policy, have_display, now);
	if (step == POWER_STEP_SLEEP) {
		/* Before the always-on face reads the sensor its own way. */
		brightness_slept(now);
		clockapps_on_sleep();
		settings_save();
		screen = screen_wanted(now);
		if (screen == SCREEN_OFF)
			display_sleep();
		if (have_ui) {
			stack_on_sleep(now);
			ui_hide_notification();
		}
		if (screen == SCREEN_AMBIENT)
			ambient_enter();
		struct device_state s = device;
		s.awake = false;
		state_set(s);
		timer_set_period(1000);
		cpu_clock_set_mode(CPU_CLOCK_SLOW);
		policy.awake = false;
		asleep_t = now;
		log_printf("sleep\n");
		change = POWER_SLEPT;
	} else if (step == POWER_STEP_WAKE) {
		cpu_clock_set_mode(CPU_CLOCK_FAST);
		struct device_state s = device;
		s.awake = true;
		state_set(s);
		/* The tick armed while asleep can be up to a second away, and
		 * the touch drivers retry from the passes it brings. */
		timer_set_period(1);
		timer_next(1);
		brightness_peek_end();
		if (screen == SCREEN_AMBIENT) {
			ambient_leave();
		} else if (screen == SCREEN_OFF && lit_shown) {
			display_wake_hidden();
			lit_clear();
			display_show();
		} else if (screen == SCREEN_OFF) {
			brightness_wake_dark();
			display_wake();
		} else {
			lit_clear();
		}
		bool from_dark = screen == SCREEN_OFF;
		screen = SCREEN_OFF;
		policy.awake = true;
		asleep_ms += now - asleep_t;
		idle_us = 0;
		now = time_ms();
		brightness_woke(now, from_dark);
		const char *cause = policy.charger_wake ? "charger" :
				    wake_cause          ? wake_cause :
							  "other";
		wake_worn = off_wrist_is_wake_worn(&wrist, cause, now);
		power_policy_woke(&policy, now);
		if (have_ui)
			stack_wake(now);
		log_printf("wake: %s\n", cause);
		change = POWER_WOKE;
	}
	policy.sleep_request = policy.wake_request = false;
	wake_cause = NULL;
	charger_aod_step(&charger_aod,
			 &(const struct charger_aod_input){ .awake = policy.awake,
							    .cable = batt_has_cable() },
			 now, charger_aod_ms());
	/* Asleep on the charger the nightstand setting picked; once off the
	 * charger the normal one applies, either way. The picture stays off
	 * until the face is drawn, or the last screen would flash up. */
	if (!policy.awake) {
		enum screen_state want = screen_wanted(now);
		screen_tell(want, now);
		bool reading = false;
		if (want == SCREEN_LIT) {
			enum peek_lux l = brightness_peek_step(now, screen == SCREEN_LIT);
			reading = l == PEEK_LUX_WAIT;
			if (l == PEEK_LUX_CHANGED) {
				cpu_clock_set_mode(CPU_CLOCK_FAST);
				light_fill();
				display_set_brightness(brightness_peek_tilt_light().dbv);
				cpu_clock_set_mode(CPU_CLOCK_SLOW);
			}
		} else {
			brightness_peek_end();
		}
		lit_pending = !reading && lit_waits(want, now);
		/* Too bright for the tilt light to help: the hub's display shows
		 * with the screen dark. */
		if (!reading && !lit_pending)
			screen_set(want == SCREEN_LIT && !brightness_peek_tilt_light().dbv ?
					   SCREEN_OFF :
					   want);
	} else {
		lit_pending = false;
		screen_tell(SCREEN_OFF, now);
	}
	if (screen == SCREEN_AMBIENT && !policy.awake && rtc_read() / 60 != ambient_minute) {
		cpu_clock_set_mode(CPU_CLOCK_FAST);
		ambient_draw();
		cpu_clock_set_mode(CPU_CLOCK_SLOW);
	}
	*now_p = now;
	return change;
}

/* Asleep (or without a display), wait for the next thing to do: the
 * next tick while anything is pending, else as long as app_get_next_ms and
 * the Bluetooth and sensor hub links allow, with the cluster parked
 * when they can sleep too. */
/* Asleep, what ended each wait: the deadline that was due, or the
 * interrupt that came before it. A pass that did not wait at all counts
 * as "busy". */
#define WOKE_KINDS 8

static struct woke {
	const char *name;
	unsigned irq;
	uint32_t count;
} woke[WOKE_KINDS];

static void woke_count(const char *name, unsigned irq)
{
	for (unsigned i = 0; i < WOKE_KINDS; i++)
		if (woke[i].count && woke[i].name == name && woke[i].irq == irq) {
			woke[i].count++;
			return;
		}
	for (unsigned i = 0; i < WOKE_KINDS - 1; i++)
		if (!woke[i].count) {
			woke[i] = (struct woke){ name, irq, 1 };
			return;
		}
	woke[WOKE_KINDS - 1].name = "other";
	woke[WOKE_KINDS - 1].irq = 0;
	woke[WOKE_KINDS - 1].count++;
}

const char *power_take_woke_by(void)
{
	static char text[160];
	unsigned len = 0;
	text[0] = 0;
	for (;;) {
		struct woke *top = NULL;
		for (unsigned i = 0; i < WOKE_KINDS; i++)
			if (woke[i].count && (!top || woke[i].count > top->count))
				top = &woke[i];
		if (!top || len >= sizeof text - 1)
			break;
		int w;
		if (!top->name) {
			unsigned base = top->irq >= IRQ_LAST_MPM  ? IRQ_LAST_MPM :
					top->irq >= IRQ_LAST_GPIO ? IRQ_LAST_GPIO :
								    0;
			w = snprintf(text + len, sizeof text - len, "%s%lu %s %u", len ? ", " : "",
				     top->count,
				     base == IRQ_LAST_MPM ? "mpm" :
				     base                 ? "gpio" :
							    "irq",
				     top->irq - base);
		} else
			w = snprintf(text + len, sizeof text - len, "%s%lu %s", len ? ", " : "",
				     top->count, top->name);
		if (w > 0)
			len += (unsigned)w;
		top->count = 0;
	}
	memset(woke, 0, sizeof woke);
	return len ? text : "nothing";
}

void power_idle(uint32_t app_next_ms, const char *why, bool precise)
{
	/* A USB completion that landed after this pass's poll would wait
	 * for the next tick, a second asleep, and adb needs several per
	 * message: go round again instead, at full speed, as a pass on the
	 * sleep clock takes over 100 ms. */
	if (usb_is_busy() || console_is_hurried()) {
		if (!policy.awake && cpu_clock_is_slow())
			cpu_clock_set_mode(CPU_CLOCK_FAST);
		if (!policy.awake)
			woke_count("busy", 0);
		return;
	}
	if ((have_display && policy.awake) || haptics_is_busy() || screenshot_is_busy() ||
	    !timer_ticks() || sched_has_pending()) {
		if (!policy.awake)
			woke_count("busy", 0);
		return;
	}
	bool quiet = !have_display || policy.awake || display_rest();
	bool cluster = quiet && !policy.awake && usb_is_resting() && bt_can_power_collapse() &&
		       (!have_hub || hub_can_power_collapse());
	if (!policy.awake)
		cpu_clock_set_mode(CPU_CLOCK_SLOW);
	if (cluster) {
		bt_power_collapse(true);
		hub_power_collapse(true);
		cpu_clock_park();
	}
	uint32_t next = 1000;
	if (usb_is_connected())
		why = "usb tick";
	if (!policy.awake && !usb_is_connected()) {
		uint32_t bt_ms = bt_get_idle_ms(), lpm_ms = bt_lpm_get_next_ms();
		next = app_next_ms;
		if (bt_ms < next) {
			next = bt_ms;
			why = "bt";
		}
		if (lpm_ms < next) {
			next = lpm_ms;
			why = "bt sleep";
		}
		uint32_t minute = (60 - rtc_read() % 60) * 1000;
		if (screen == SCREEN_AMBIENT && minute < next) {
			next = minute;
			why = "ambient minute";
		}
		if (next > MAX_SLEEP_MS) {
			next = MAX_SLEEP_MS;
			why = "longest sleep";
		}
	}
	if (!policy.awake && have_hub && !hub_can_power_collapse() && next > 50) {
		next = 50;
		why = "hub busy";
	}
	uint32_t lux = policy.awake ? UINT32_MAX : brightness_get_next_ms(time_ms()),
		 hub = hub_screen_next_ms(time_ms());
	if (lux < next) {
		next = lux;
		why = "light";
	}
	if (hub < next) {
		next = hub;
		why = "hub screen";
	}
	/* The watchdog counts on the sleep clock through a cluster power
	 * collapse, where its bark cannot wake the core, so a wake that
	 * comes late would end in a bite with no record. As the vendor
	 * kernel does for suspend, it is off across a long or cluster sleep,
	 * and a wake later than planned is logged instead. A short wake, a
	 * busy hub's or a precise one's, sets the timer too, or the next is
	 * the second's tick. */
	bool hub_busy = have_hub && !hub_can_power_collapse();
	bool long_sleep = !policy.awake && (next > 1000 || cluster || lux != UINT32_MAX ||
					    hub != UINT32_MAX || hub_busy || precise);
	if (long_sleep) {
		timer_set_period(next);
		timer_next(next);
		wdt_stop();
	}
	uint32_t t0 = time_ms(), i0 = time_us();
	irq_last = ~0u;
	cpu_idle(cluster);
	uint32_t slept = time_ms() - t0;
	if (policy.awake) {
		idle_us += time_us() - i0;
	} else {
		if (slept + 1 >= next)
			woke_count(why, 0);
		else
			woke_count(irq_last == ~0u ? "busy" : NULL, irq_last == ~0u ? 0 : irq_last);
	}
	if (long_sleep) {
		wdt_arm(3000, 4000, NULL);
		timer_set_period(1000);
		timer_next(1);
		if (slept > next + 1000)
			log_printf("power: woke %lu ms after a %lu ms sleep\n", slept, next);
	}
	if (cluster) {
		cpu_clock_unpark();
		hub_power_collapse(false);
		bt_power_collapse(false);
		cpu_clock_set_mode(CPU_CLOCK_FAST);
	}
}

void power_screen_gone(void)
{
	struct device_state s = device;
	s.screen = DEVICE_SCREEN_OFF;
	state_set(s);
}

bool power_has_tilt_light(void)
{
	return hub_has_screen() || board->hands;
}

bool power_is_ambient(void)
{
	return !policy.awake && screen == SCREEN_AMBIENT;
}

int32_t power_peek_tilt_light(struct tilt_light *light)
{
	return brightness_peek_seen(light);
}

void power_tilt_light_fix(const struct tilt_light *b)
{
	brightness_peek_fix(b);
}

/* Awake with nothing to draw on a panel that keeps its own picture:
 * the core waits for the next thing to do, not for each 1 ms tick,
 * which kept it from deep sleep. Within a second, for the watchdog. */
void power_rest(uint32_t next)
{
	if (!policy.awake || usb_is_busy() || sched_has_pending() || console_is_hurried())
		return;
	uint32_t now = time_ms(), mine = awake_next_ms(now), bt_ms = bt_get_idle_ms(),
		 lpm_ms = bt_lpm_get_next_ms();
	if (mine < next)
		next = mine;
	if (bt_ms < next)
		next = bt_ms;
	if (lpm_ms < next)
		next = lpm_ms;
	bool hub_quiet = !have_hub || hub_can_power_collapse();
	if (!hub_quiet && next > 50)
		next = 50;
	if (next > 1000)
		next = 1000;
	if (!next)
		return;
	bool deep = hub_quiet && usb_is_resting() && bt_can_power_collapse() && display_rest();
	timer_set_period(next);
	timer_next(next);
	uint32_t i0 = time_us();
	cpu_idle(deep);
	idle_us += time_us() - i0;
	timer_set_period(1);
	timer_next(1);
}

uint32_t power_take_wakeups(void)
{
	uint32_t n = wakeups;
	wakeups = 0;
	return n;
}

void power_count_idle(uint32_t us)
{
	idle_us += us;
}

uint32_t power_take_idle_us(void)
{
	uint32_t us = idle_us;
	idle_us = 0;
	return us;
}

/* Time asleep since the last call. */
uint32_t power_take_slept_ms(uint32_t now)
{
	uint32_t slept = asleep_ms + (policy.awake ? 0 : now - asleep_t);
	asleep_ms = 0;
	if (!policy.awake)
		asleep_t = now;
	return slept;
}

/* Timepiece: the hub shows the time on its own display with the watch
 * off. With a charger in, the PMIC powers straight back on, so there the
 * watch waits with its screen off instead: the power key restarts it,
 * and pulling the cable powers it off for real. */
void power_timepiece(void)
{
	if (!hub_show_timepiece()) {
		log_printf("timepiece: the hub did not take it on, staying on\n");
		return;
	}
	if (!batt_has_cable()) {
		power_off_arm();
		reboot();
	}
	if (have_display && !display_is_released())
		display_sleep();
	log_printf("timepiece: on the charger, waiting for the power key\n");
	for (;;) {
		wdt_feed();
		batt_poll();
		hub_poll();
		if (power_key_is_down()) {
			log_printf("timepiece: power key, restarting\n");
			reboot();
		}
		if (!batt_has_cable()) {
			log_printf("timepiece: charger gone, powering off\n");
			power_off_arm();
			reboot();
		}
		delay_ms(100);
	}
}
