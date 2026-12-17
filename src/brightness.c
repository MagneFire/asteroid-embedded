/* The panel's level while awake. */
#include "asteroid.h"
#include "display/display.h"
#include "sensors/auto_brightness.h"
#include "brightness.h"
#include "power.h"

/* The read interval, the sensor's integration time and mce's fade time. */
#define LIGHT_READ_MS      250
#define LIGHT_INTEGRATE_MS 60
#define LIGHT_FADE_MS      1000
#define DCS_FADE_STEP_MS   100
#define FADE_IN_STEP_MS    16
/* How long a fade in waits for the first light reading, and for the picture. */
#define FADE_LIGHT_WAIT_MS   400
#define FADE_PICTURE_WAIT_MS 1500

static bool have_display;

static struct auto_brightness autob;
static bool light_on, light_reading;
static uint32_t light_t, fade_t, step_t;
static int fade_from, fade_to, fade_now;
static uint32_t fade_ms = LIGHT_FADE_MS, fade_in_ms;
static bool fading_in, fade_held, fade_shown, light_seen;
static uint32_t held_t, shown_t;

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

bool brightness_auto(void)
{
	return board->light && setting_get(SETTING_AUTO_BRIGHTNESS);
}

int brightness_wanted(void)
{
	int b = setting_get(power_nightstand() ? SETTING_NIGHTSTAND_BRIGHTNESS :
						 SETTING_BRIGHTNESS);
	return brightness_auto() ? auto_brightness_percent(&autob, b) : b;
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
	bool on = power_awake() && have_display && !hold && brightness_auto();
	if (on != light_on)
		light_follow(on, now);
	if (on && light_reading && now - light_t >= LIGHT_INTEGRATE_MS) {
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
	} else if (on && !light_reading && now - light_t >= LIGHT_READ_MS) {
		light_start();
		light_reading = true;
		light_t = now;
	}
	if (!power_awake() || !have_display || hold)
		return;
	if (fade_held && !fade_release(now))
		return;
	/* Without a backlight chip a step waits for the frame being sent, so take fewer. */
	if (fade_now != fade_to && (board->backlight || now - step_t >= fade_step_ms())) {
		uint32_t gone = now - fade_t;
		int b = brightness_fade(fade_from, fade_to, gone, fade_ms);
		if (b != fade_now) {
			fade_now = b;
			step_t = now;
			display_set_brightness((uint8_t)(b * 255 / 100));
		}
	}
	if (fade_now == fade_to)
		fade_in_end();
}

uint32_t brightness_next_ms(uint32_t now)
{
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
	static bool ns;
	if (power_nightstand() != ns) {
		ns = !ns;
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
