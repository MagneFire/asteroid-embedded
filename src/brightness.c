/* The panel's level awake, for the always-on face and behind a peek. */
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "display/display.h"
#include "sensors/auto_brightness.h"
#include "brightness.h"
#include "power.h"
#include "settings.h"

/* The read interval, the sensor's integration time and mce's fade time. */
#define LIGHT_READ_MS      250
#define LIGHT_INTEGRATE_MS 60
#define LIGHT_FADE_MS      1000
#define DCS_FADE_STEP_MS   100
#define FADE_IN_STEP_MS    16
/* How long a fade in waits for the first light reading, and for the picture. */
#define FADE_LIGHT_WAIT_MS   400
#define FADE_PICTURE_WAIT_MS 1500
/* catfish's hub sends its first reading after about 330 ms. */
#define LUX_WAIT_MS 600

static bool have_display;

static struct auto_brightness autob;
static bool light_on, light_reading;
static uint32_t light_t, fade_t, step_t;
static int fade_from, fade_to, fade_now;
static uint32_t fade_ms = LIGHT_FADE_MS, fade_in_ms;
static bool fading_in, fade_held, fade_shown, light_seen;
static uint32_t held_t, shown_t;

static enum {
	LUX_IDLE,
	LUX_READING,
	LUX_WATCHING,
	LUX_DONE
} lux_state;

static uint32_t lux_t;
static int32_t lux_seen = -1;
static struct tilt_light lit, lit_fixed;
static bool lit_is_fixed;

void brightness_fade_in(uint32_t ms)
{
	fade_in_ms = ms;
}

void brightness_fade_shown(uint32_t now)
{
	if (fade_held && !fade_shown) {
		fade_shown = true;
		shown_t = now;
	}
}

/* Dark until the light is known, so the fade goes to the right brightness at once. */
static bool fade_release(uint32_t now)
{
	if (fade_shown ? light_on && !light_seen && now - shown_t < FADE_LIGHT_WAIT_MS :
			 now - held_t < FADE_PICTURE_WAIT_MS)
		return false;
	fade_held = false;
	fade_from = fade_now = 0;
	fade_t = step_t = now;
	return true;
}

static uint32_t fade_step_ms(void)
{
	return fading_in ? FADE_IN_STEP_MS : DCS_FADE_STEP_MS;
}

static void fade_in_end(void)
{
	fading_in = fade_held = false;
	fade_ms = LIGHT_FADE_MS;
}

static bool is_auto_brightness_enabled(void)
{
	return board->light && setting_get(SETTING_AUTO_BRIGHTNESS);
}

static int brightness_wanted(void)
{
	int percent = setting_get(power_is_nightstand() ? SETTING_NIGHTSTAND_BRIGHTNESS :
							  SETTING_BRIGHTNESS);
	if (is_auto_brightness_enabled())
		percent = auto_brightness_update_percent(&autob, percent);
	return brightness_clamp_awake_percent(percent, power_is_cinema_on());
}

void brightness_apply(void)
{
	fade_from = fade_to = fade_now = brightness_wanted();
	fade_in_end();
	display_set_brightness((uint8_t)(fade_now * 255 / 100));
}

static void light_follow(bool on, uint32_t now)
{
	light_on = on;
	light_reading = false;
	light_keep(on);
	auto_brightness_reset(&autob);
	autob.levels = board->panel.brightness_levels;
	autob.hysteresis = board->panel.brightness_hysteresis;
	light_seen = false;
	light_t = now - LIGHT_READ_MS;
}

void brightness_pass(uint32_t now, bool hold)
{
	bool active = power_is_awake() && have_display && !hold && is_auto_brightness_enabled();
	if (active != light_on)
		light_follow(active, now);
	if (active && light_reading && now - light_t >= LIGHT_INTEGRATE_MS) {
		light_reading = false;
		int32_t lux = light_finish();
		if (lux >= 0) {
			auto_brightness_add(&autob, lux, now);
			light_seen = true;
			int b = brightness_wanted();
			if (b != fade_to) {
				log_printf("light: %ld lux, brightness %d\n", lux, b);
				if (!fading_in) {
					fade_from = fade_now;
					fade_t = now;
				}
				fade_to = b;
			}
		}
	} else if (active && !light_reading && now - light_t >= LIGHT_READ_MS) {
		light_start();
		light_reading = true;
		light_t = now;
	}
	if (!power_is_awake() || !have_display || hold)
		return;
	if (fade_held && !fade_release(now))
		return;
	/* Without a backlight chip a step waits for the frame being sent, so take fewer. */
	if (fade_now != fade_to && (board->backlight || now - step_t >= fade_step_ms())) {
		uint32_t gone = now - fade_t;
		int level = brightness_calc_fade(fade_from, fade_to, gone, fade_ms);
		if (level != fade_now) {
			fade_now = level;
			step_t = now;
			display_set_brightness((uint8_t)(level * 255 / 100));
		}
	}
	if (fade_now == fade_to)
		fade_in_end();
}

/* The hub's interrupt brings the reading, so the wait can sleep. */
static uint32_t lux_next_ms(uint32_t now)
{
	if (lux_state != LUX_READING)
		return UINT32_MAX;
	uint32_t gone = now - lux_t;
	return gone >= LUX_WAIT_MS ? 1 : LUX_WAIT_MS - gone;
}

uint32_t brightness_get_next_ms(uint32_t now)
{
	if (!power_is_awake())
		return lux_next_ms(now);
	uint32_t next = UINT32_MAX;
	if (light_on) {
		uint32_t light =
			ms_left(light_t, light_reading ? LIGHT_INTEGRATE_MS : LIGHT_READ_MS, now);
		if (light < next)
			next = light;
	}
	if (fade_held) {
		uint32_t held = fade_shown ? ms_left(shown_t, FADE_LIGHT_WAIT_MS, now) :
					     ms_left(held_t, FADE_PICTURE_WAIT_MS, now);
		if (held < next)
			next = held;
	} else if (fade_now != fade_to) {
		uint32_t step = board->backlight ? 1 : ms_left(step_t, fade_step_ms(), now);
		if (step < next)
			next = step;
	}
	return next;
}

void brightness_tick(void)
{
	static bool nightstand;
	if (power_is_nightstand() != nightstand) {
		nightstand = !nightstand;
		brightness_apply();
	}
}

void brightness_init(bool display)
{
	have_display = display;
}

void brightness_slept(uint32_t now)
{
	light_follow(false, now);
}

void brightness_wake_dark(void)
{
	if (fade_in_ms)
		display_set_brightness(0);
}

void brightness_woke(uint32_t now, bool from_dark)
{
	if (fade_in_ms && from_dark) {
		fade_from = fade_now = 0;
		fade_to = brightness_wanted();
		fade_t = step_t = now;
		fade_ms = fade_in_ms;
		fading_in = fade_held = true;
		fade_shown = false;
		held_t = now;
	}
	fade_in_ms = 0;
}

static void ambient_backlight(void)
{
	static uint8_t shown;
	int32_t lux = light_finish();
	uint8_t code = brightness_calc_aod_code(board->aod_curve, lux, board->backlight_aod_code);
	if (code != shown)
		log_printf("light: %ld lux, code %u\n", lux, code);
	shown = code;
	display_set_backlight_code(code);
}

static uint8_t aod_level(void)
{
	unsigned percent = is_auto_brightness_enabled() ? board->panel.aod_auto_percent : 0;
	return brightness_calc_aod_level(percent ? brightness_wanted() : 0, percent);
}

void brightness_aod_begin(void)
{
	if (board->backlight_aod_code)
		light_start();
}

void brightness_aod_show(bool entering)
{
	if (entering) {
		if (!board->backlight_aod_code)
			display_set_brightness(aod_level());
	} else if (board->backlight_aod_code) {
		ambient_backlight();
	}
}

static void tilt_light_pick(int32_t lux, uint32_t now)
{
	lux_seen = lux;
	lit = lit_is_fixed ? lit_fixed :
			     brightness_calc_tilt_light(lux, setting_get(SETTING_TILT_LIGHT_COLOR));
	log_printf("backlight: %ld lux after %lu ms, %u/%u %s\n", (long)lux,
		   (unsigned long)(now - lux_t), lit.dbv, lit.pixel, lit.red ? "red" : "white");
}

/* Read once, before the screen lights, as the sensor would see the screen. */
enum peek_lux brightness_peek_step(uint32_t now, bool lit_now)
{
	if (lux_state == LUX_DONE)
		return PEEK_LUX_READY;
	if (!board->light) {
		lux_t = now;
		tilt_light_pick(-1, now);
		lux_state = LUX_DONE;
		return PEEK_LUX_READY;
	}
	if (lux_state == LUX_IDLE) {
		lux_state = LUX_READING;
		lux_t = now;
		light_keep(true);
		light_start();
		return PEEK_LUX_WAIT;
	}
	int32_t lux = light_finish();
	if (lux_state == LUX_WATCHING) {
		if (lux <= TILT_LIGHT_DARK_LUX)
			return PEEK_LUX_READY;
		tilt_light_pick(lux, now);
		light_keep(false);
		lux_state = LUX_DONE;
		return lit_now && lit.dbv ? PEEK_LUX_CHANGED : PEEK_LUX_READY;
	}
	if (lux < 0 && now - lux_t < LUX_WAIT_MS)
		return PEEK_LUX_WAIT;
	tilt_light_pick(lux, now);
	/* A sleeve over the sensor reads as dark too, so keep reading for one that comes off. */
	if (lux >= 0 && lux <= TILT_LIGHT_DARK_LUX && !lit_is_fixed) {
		lux_state = LUX_WATCHING;
		return PEEK_LUX_READY;
	}
	light_keep(false);
	lux_state = LUX_DONE;
	return PEEK_LUX_READY;
}

struct tilt_light brightness_peek_tilt_light(void)
{
	return lit;
}

void brightness_peek_end(void)
{
	if (lux_state == LUX_READING || lux_state == LUX_WATCHING)
		light_keep(false);
	lux_state = LUX_IDLE;
}

int32_t brightness_peek_seen(struct tilt_light *b)
{
	*b = lit;
	return lux_seen;
}

void brightness_peek_fix(const struct tilt_light *b)
{
	lit_is_fixed = b;
	if (b)
		lit_fixed = *b;
}
