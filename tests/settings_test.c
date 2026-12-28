/* The settings' keys, defaults and what reaches the store, with a few
 * keys of a fake store. Changed settings stay marked when a write fails,
 * and a failing store is tried again only after a minute. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "check.h"
#include "storage/storage.h"
#include "settings.h"

static const struct board plain;
const struct board *board = &plain;

static struct {
	char key[32];
	uint8_t val;
	bool used;
} store[SETTINGS + 4];

static uint32_t now;

uint32_t time_ms(void)
{
	return now;
}

bool store_is_quiet(void)
{
	return true;
}

static int result, tries;
static const char *no_room;
static char written[256];

int kv_get(const char *key, void *buf, unsigned size)
{
	for (unsigned i = 0; i < sizeof store / sizeof store[0]; i++)
		if (store[i].used && !strcmp(store[i].key, key)) {
			*(uint8_t *)buf = store[i].val;
			return 1;
		}
	return KV_NOT_FOUND;
}

int kv_set(const char *key, const void *val, unsigned len)
{
	tries++;
	if (no_room && !strcmp(key, no_room))
		return KV_FULL;
	if (!result) {
		unsigned i = 0;
		while (store[i].used && strcmp(store[i].key, key))
			i++;
		snprintf(store[i].key, sizeof store[i].key, "%s", key);
		store[i].val = *(const uint8_t *)val;
		store[i].used = true;
		strcat(written, key);
		strcat(written, " ");
	}
	return result;
}

static void poll(uint32_t ms)
{
	now += ms;
	settings_poll(now);
}

static void quick_panel(void)
{
	for (int a = 0; a < SETTINGS; a++)
		for (int b = a + 1; b < SETTINGS; b++)
			CHECKF(strcmp(setting_get_name(a), setting_get_name(b)), "%s twice",
			       setting_get_name(a));

	/* Nothing hidden and the charging animation on. */
	CHECK(setting_get(SETTING_QUICK_HIDDEN) == 0);
	CHECK(setting_get(SETTING_QUICK_ANIM) == 1);

	setting_set(SETTING_QUICK_HIDDEN, 0x15);
	setting_set(SETTING_QUICK_ANIM, 1);
	CHECK(tries == 0);
	/* Written once they have been quiet, and only the ones that changed. */
	settings_poll(now = 1000);
	CHECK(tries == 0);
	settings_poll(now = 2500);
	CHECK(tries == 1);
	CHECK(kv_get("quick.hidden", &(uint8_t){ 0 }, 1) == 1);
	uint8_t v = 0;
	kv_get("quick.hidden", &v, 1);
	CHECK(v == 0x15);
	CHECK(kv_get("quick.anim", &v, 1) == KV_NOT_FOUND);
}

/* A key from an older version is left alone. */
static void old_key(void)
{
	snprintf(store[0].key, sizeof store[0].key, "cinema.aod");
	store[0].val = 0;
	store[0].used = true;
	CHECK(setting_get(SETTING_AOD) == 1);
	for (int i = 0; i < SETTINGS; i++)
		CHECK(strcmp(setting_get_name(i), "cinema.aod"));
}

int main(void)
{
	old_key();
	quick_panel();
	tries = 0;
	written[0] = 0;

	setting_set(SETTING_VIBRATION, 0);
	setting_set(SETTING_AOD, 0);
	poll(1999);
	CHECK(tries == 0);
	poll(1);
	CHECK(tries == 2 && !strcmp(written, "vibrate aod "));

	written[0] = 0;
	tries = 0;
	result = -EIO;
	setting_set(SETTING_VIBRATION, 1);
	setting_set(SETTING_AOD, 1);
	poll(2000);
	CHECK(tries == 1);
	for (int i = 0; i < 59; i++)
		poll(1000);
	settings_save();
	CHECK(tries == 1);
	poll(1000);
	CHECK(tries == 2 && !written[0]);
	settings_flush();
	CHECK(tries == 3);
	result = 0;
	setting_set(SETTING_TAP, 0);
	poll(2000);
	CHECK(tries == 3);
	poll(58000);
	CHECK(!strcmp(written, "vibrate aod tap "));

	written[0] = 0;
	no_room = "vibrate";
	setting_set(SETTING_VIBRATION, 0);
	setting_set(SETTING_AOD, 0);
	settings_flush();
	CHECK(!strcmp(written, "aod "));
	settings_forget();
	tries = 0;
	settings_flush();
	poll(100000);
	CHECK(tries == 0);

	no_room = NULL;
	result = KV_NO_STORE;
	setting_set(SETTING_VIBRATION, 1);
	setting_set(SETTING_AOD, 1);
	poll(2000);
	poll(4000000);
	settings_flush();
	CHECK(tries == 1 && setting_get(SETTING_AOD) == 1);

	if (failures)
		printf("settings_test: %d failures\n", failures);
	return failures != 0;
}
