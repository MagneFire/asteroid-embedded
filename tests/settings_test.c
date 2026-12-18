/* The settings' keys, defaults and what reaches the store, with a few
 * keys of a fake store. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "storage/storage.h"
#include "check.h"

static struct board fake_board;
const struct board *board = &fake_board;

static struct {
	char key[32];
	uint8_t val;
	bool used;
} store[SETTINGS + 4];

static int sets;

int kv_get(const char *key, void *buf, unsigned size)
{
	for (unsigned i = 0; i < sizeof store / sizeof store[0]; i++)
		if (store[i].used && !strcmp(store[i].key, key)) {
			*(uint8_t *)buf = store[i].val;
			return 1;
		}
	return -1;
}

int kv_set(const char *key, const void *val, unsigned len)
{
	unsigned i = 0;
	while (store[i].used && strcmp(store[i].key, key))
		i++;
	snprintf(store[i].key, sizeof store[i].key, "%s", key);
	store[i].val = *(const uint8_t *)val;
	store[i].used = true;
	sets++;
	return 0;
}

bool store_quiet(void)
{
	return true;
}

static uint32_t now;

uint32_t time_ms(void)
{
	return now;
}

int main(void)
{
	for (int a = 0; a < SETTINGS; a++)
		for (int b = a + 1; b < SETTINGS; b++)
			CHECKF(strcmp(setting_name(a), setting_name(b)), "%s twice",
			       setting_name(a));

	/* Nothing hidden and the charging animation on. */
	CHECK(setting_get(SETTING_QUICK_HIDDEN) == 0);
	CHECK(setting_get(SETTING_QUICK_ANIM) == 1);

	setting_set(SETTING_QUICK_HIDDEN, 0x15);
	setting_set(SETTING_QUICK_ANIM, 1);
	CHECK(sets == 0);
	/* Written once they have been quiet, and only the ones that changed. */
	settings_poll(now = 1000);
	CHECK(sets == 0);
	settings_poll(now = 2500);
	CHECK(sets == 1);
	CHECK(kv_get("quick.hidden", &(uint8_t){ 0 }, 1) == 1);
	uint8_t v = 0;
	kv_get("quick.hidden", &v, 1);
	CHECK(v == 0x15);
	CHECK(kv_get("quick.anim", &v, 1) == -1);

	if (failures)
		return 1;
	printf("settings ok\n");
	return 0;
}
