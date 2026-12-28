/* User settings, one byte each in the key-value store under their own
 * key, read on first use. Changing one only marks it; main applies it,
 * and settings_poll writes the changed ones to the store once they have
 * been quiet for FLUSH_MS (a brightness drag is many changes), or
 * settings_save right away before a sleep, settings_flush a reboot. */
#include "asteroid.h"
#include "board/board.h"
#include "storage/storage.h"
#include "settings.h"

static const struct {
	const char *key;
	uint8_t init;
} table[SETTINGS] = {
	[SETTING_BRIGHTNESS] = { "brightness", 100 },
	[SETTING_BLUETOOTH] = { "bt", 1 },
	[SETTING_VIBRATION] = { "vibrate", 1 },
	[SETTING_AOD] = { "aod", 1 },
	[SETTING_CLOCK12] = { "clock12", 0 },
	[SETTING_WATCHFACE] = { "watchface", 0 },
	[SETTING_NIGHTSTAND] = { "nightstand", 1 },
	[SETTING_LAUNCHER] = { "launcher", 0 },
	[SETTING_TILT] = { "tilt", 1 },
	[SETTING_TAP] = { "tap", 1 },
	[SETTING_FAHRENHEIT] = { "fahrenheit", 0 },
	[SETTING_NIGHTSTAND_BRIGHTNESS] = { "nightstand.brightness", 30 },
	[SETTING_NIGHTSTAND_DELAY] = { "nightstand.delay", 5 },
	[SETTING_NIGHTSTAND_AOD] = { "nightstand.aod", 1 },
	[SETTING_BURN_IN] = { "burnin", 1 },
	[SETTING_NIGHTSTAND_ROTATE] = { "nightstand.rotate", 1 },
	[SETTING_AUTO_BRIGHTNESS] = { "brightness.auto", 1 },
	[SETTING_STEP_GOAL] = { "steps.goal", 16 },
	[SETTING_HEIGHT] = { "body.height", 170 },
	[SETTING_WEIGHT] = { "body.weight", 70 },
	[SETTING_HR_INTERVAL] = { "hr.interval", 0 },
	[SETTING_AGE] = { "body.age", 30 },
	[SETTING_MALE] = { "body.male", 0 },
	[SETTING_TILT_LIGHT_COLOR] = { "backlight.color", 0 },
	[SETTING_OFF_WRIST] = { "offwrist", 1 },
	[SETTING_QUICK_HIDDEN] = { "quick.hidden", 0 },
	[SETTING_QUICK_ANIM] = { "quick.anim", 1 },
};

#define FLUSH_MS 2000
#define RETRY_MS 60000u

static uint8_t values[SETTINGS];
static bool loaded, failed;
static uint32_t dirty, last_set, failed_t;
_Static_assert(SETTINGS <= 32, "dirty mask too small");

const char *setting_get_name(enum setting setting)
{
	return table[setting].key;
}

static uint8_t setting_init(enum setting s)
{
	if (s == SETTING_BRIGHTNESS && board->brightness_init)
		return board->brightness_init;
	if (s == SETTING_AOD && board->aod_off)
		return 0;
	return table[s].init;
}

int setting_get(enum setting s)
{
	if (!loaded) {
		for (unsigned i = 0; i < SETTINGS; i++)
			if (kv_get(table[i].key, &values[i], 1) != 1)
				values[i] = setting_init(i);
		loaded = true;
	}
	return values[s];
}

void setting_set(enum setting s, int v)
{
	setting_get(s);
	if (values[s] == (uint8_t)v)
		return;
	values[s] = (uint8_t)v;
	dirty |= 1u << s;
	last_set = time_ms();
}

void settings_flush(void)
{
	failed = false;
	for (unsigned i = 0; dirty && i < SETTINGS; i++) {
		if (!(dirty & 1u << i))
			continue;
		int ret = kv_set(table[i].key, &values[i], 1);
		if (!ret) {
			dirty &= ~(1u << i);
			continue;
		}
		if (ret == KV_NO_STORE) {
			dirty = 0;
			break;
		}
		failed = true;
		/* A full store still takes the settings it already has. */
		if (ret != KV_FULL)
			break;
	}
	failed_t = time_ms();
}

void settings_save(void)
{
	if (dirty && (!failed || time_ms() - failed_t >= RETRY_MS) && store_is_quiet())
		settings_flush();
}

void settings_forget(void)
{
	dirty = 0;
}

void settings_poll(uint32_t now)
{
	if (now - last_set >= FLUSH_MS)
		settings_save();
}
