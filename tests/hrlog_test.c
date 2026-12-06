/* The heart rate log on the host: measuring at whole intervals, the
 * timeout, no skin, the interval off and changed, the clock set back
 * and set while measuring, the clock's end, the ring and a reload from
 * the store. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "storage/storage.h"
#include "hrlog.h"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static uint8_t stored[1024];
static int stored_len = -2, writes;

void log_printf(const char *fmt, ...)
{
}

int kv_get(const char *key, void *buf, unsigned size)
{
	if (stored_len > 0)
		memcpy(buf, stored, (unsigned)stored_len < size ? (unsigned)stored_len : size);
	return stored_len;
}

int kv_set(const char *key, const void *val, unsigned len)
{
	memcpy(stored, val, len);
	stored_len = (int)len;
	writes++;
	return 0;
}

/* The monotonic clock runs with the RTC, skew apart: setting the RTC
 * moves skew the other way. */
static uint32_t skew;

static bool poll(uint32_t rtc, unsigned interval_min, uint32_t bpm, int contact, bool *bare)
{
	return hrlog_poll(rtc * 1000u + skew, rtc, interval_min, bpm, contact, bare);
}

static uint32_t next(uint32_t rtc, unsigned interval_min)
{
	return hrlog_next_ms(rtc * 1000u + skew, rtc, interval_min);
}

static void set_rtc(uint32_t from, uint32_t to)
{
	skew += (from - to) * 1000u;
}

/* Waiting for the slot at rtc. */
static bool before_slot(uint32_t rtc)
{
	return !poll(rtc - 1, 0, 0, -1, NULL) && !poll(rtc - 1, 10, 0, -1, NULL) &&
	       next(rtc - 1, 10) == 1000;
}

int main(void)
{
	uint32_t t[HRLOG_SAMPLES];
	uint8_t bpm[HRLOG_SAMPLES];
	hrlog_init();

	/* Off: never on, nothing to wake for. */
	CHECK(!poll(1000, 0, 0, -1, NULL));
	CHECK(next(1000, 0) == UINT32_MAX);

	/* Every 10 min: on at the next whole 10 min, off with a reading. */
	CHECK(!poll(1000, 10, 0, -1, NULL));
	CHECK(next(1000, 10) == 200000);
	CHECK(!poll(1199, 10, 0, -1, NULL));
	CHECK(poll(1200, 10, 0, -1, NULL));
	CHECK(next(1200, 10) == HRLOG_TIMEOUT_S * 1000);
	CHECK(poll(1230, 10, 0, -1, NULL));
	CHECK(!poll(1240, 10, 72, -1, NULL));
	CHECK(writes == 1);
	CHECK(next(1240, 10) == 560000);

	/* No reading in time: off, nothing kept, on again at the next slot. */
	CHECK(poll(1800, 10, 0, -1, NULL));
	CHECK(!poll(1800 + HRLOG_TIMEOUT_S, 10, 0, -1, NULL));
	CHECK(writes == 1);
	CHECK(!poll(2000, 10, 0, -1, NULL));
	CHECK(poll(2400, 10, 0, -1, NULL));
	CHECK(!poll(2410, 10, 80, -1, NULL));

	/* No skin for HRLOG_NO_CONTACT_S: off early, said once. Skin again
	 * in between starts the time over; unknown does too. */
	bool bare = true;
	CHECK(!poll(2500, 10, 0, 0, &bare) && !bare);
	CHECK(poll(3000, 10, 0, 0, &bare) && !bare);
	CHECK(next(3000, 10) == HRLOG_NO_CONTACT_S * 1000);
	CHECK(poll(3005, 10, 0, 1, &bare) && !bare);
	CHECK(next(3005, 10) == (HRLOG_TIMEOUT_S - 5) * 1000);
	CHECK(poll(3006, 10, 0, 0, &bare) && !bare);
	CHECK(poll(3010, 10, 0, -1, &bare) && !bare);
	CHECK(poll(3011, 10, 0, 0, &bare) && !bare);
	CHECK(poll(3011 + HRLOG_NO_CONTACT_S - 1, 10, 0, 0, &bare) && !bare);
	CHECK(!poll(3011 + HRLOG_NO_CONTACT_S, 10, 0, 0, &bare) && bare);
	CHECK(writes == 2);
	CHECK(!poll(3030, 10, 0, 0, &bare) && !bare);
	CHECK(next(3030, 10) == 570000);
	/* A reading still counts, and no skin near the timeout waits for it. */
	CHECK(poll(3600, 10, 0, 0, NULL));
	CHECK(!poll(3605, 10, 66, 0, &bare) && !bare);
	CHECK(writes == 3);
	CHECK(poll(4200, 10, 0, -1, NULL));
	CHECK(poll(4200 + HRLOG_TIMEOUT_S - 5, 10, 0, 0, &bare) && !bare);
	CHECK(next(4200 + HRLOG_TIMEOUT_S - 5, 10) == 5000);
	CHECK(!poll(4200 + HRLOG_TIMEOUT_S, 10, 0, 0, &bare) && !bare);

	/* A longer interval: the next slot moves out. The clock set back:
	 * the slot comes back with it. */
	CHECK(!poll(4500, 60, 0, -1, NULL));
	CHECK(next(4500, 60) == (7200 - 4500) * 1000);
	CHECK(!poll(100, 60, 0, -1, NULL));
	CHECK(next(100, 60) == 3500000);

	CHECK(hrlog_get(0, t, bpm, HRLOG_SAMPLES) == 3);
	CHECK(t[0] == 1240 && bpm[0] == 72 && t[1] == 2410 && bpm[1] == 80 && bpm[2] == 66);
	CHECK(hrlog_get(2000, t, bpm, HRLOG_SAMPLES) == 2 && bpm[0] == 80);

	/* The ring: the oldest go. */
	uint32_t now = 10000 * 600;
	CHECK(!poll(now - 1, 10, 0, -1, NULL));
	for (unsigned i = 0; i < HRLOG_SAMPLES + 5; i++, now += 600) {
		CHECK(poll(now, 10, 0, -1, NULL));
		poll(now + 20, 10, 60 + i % 100, -1, NULL);
	}
	unsigned n = hrlog_get(0, t, bpm, HRLOG_SAMPLES);
	CHECK(n == HRLOG_SAMPLES);
	CHECK(t[0] == 10005 * 600 + 20 && t[n - 1] == now - 600 + 20);

	/* Reloaded from the store. */
	hrlog_init();
	CHECK(hrlog_get(0, t, bpm, HRLOG_SAMPLES) == HRLOG_SAMPLES && t[0] == 10005 * 600 + 20);

	/* The clock set forward while bare: the no-skin time goes on as
	 * before, no reading lost and no early give-up. */
	now = 20000 * 600;
	CHECK(before_slot(now));
	CHECK(poll(now, 10, 0, 0, &bare) && !bare);
	set_rtc(now + 5, now + 3600);
	CHECK(poll(now + 3600, 10, 0, 0, &bare) && !bare);
	CHECK(next(now + 3600, 10) == (HRLOG_NO_CONTACT_S - 5) * 1000);
	CHECK(poll(now + 3600 + HRLOG_NO_CONTACT_S - 6, 10, 0, 0, &bare) && !bare);
	CHECK(!poll(now + 3600 + HRLOG_NO_CONTACT_S - 5, 10, 0, 0, &bare) && bare);

	/* Set back while bare: the measurement goes on, and a reading
	 * then is kept. */
	now = 21000 * 600;
	CHECK(before_slot(now));
	CHECK(poll(now, 10, 0, 0, &bare) && !bare);
	set_rtc(now + 5, now - 3600);
	CHECK(poll(now - 3600, 10, 0, 0, &bare) && !bare);
	CHECK(next(now - 3600, 10) == (HRLOG_NO_CONTACT_S - 5) * 1000);
	CHECK(!poll(now - 3599, 10, 70, 1, &bare) && !bare);
	CHECK(hrlog_last() == now - 3599);

	/* Set back with no skin: given up after the same no-skin time. */
	now = 22000 * 600;
	CHECK(before_slot(now));
	CHECK(poll(now, 10, 0, 0, &bare) && !bare);
	set_rtc(now + 5, now - 600);
	CHECK(poll(now - 600 + HRLOG_NO_CONTACT_S - 6, 10, 0, 0, &bare) && !bare);
	CHECK(!poll(now - 600 + HRLOG_NO_CONTACT_S - 5, 10, 0, 0, &bare) && bare);

	/* The interval off while bare: off, and the no-skin time gone. */
	now = 23000 * 600;
	CHECK(before_slot(now));
	CHECK(poll(now, 10, 0, 0, &bare) && !bare);
	CHECK(!poll(now + 5, 0, 0, 0, &bare) && !bare);
	CHECK(next(now + 5, 0) == UINT32_MAX);
	CHECK(next(now + 5, 10) == 595000);
	CHECK(!poll(now + 5, 10, 0, 0, &bare) && !bare);
	CHECK(poll(now + 600, 10, 0, 0, &bare) && !bare);
	CHECK(poll(now + 600 + HRLOG_NO_CONTACT_S - 1, 10, 0, 0, &bare) && !bare);
	CHECK(!poll(now + 600 + HRLOG_NO_CONTACT_S, 10, 0, 0, &bare) && bare);

	/* No skin, with nobody asking: given up all the same. */
	now = 24000 * 600;
	CHECK(before_slot(now));
	CHECK(poll(now, 10, 0, 0, NULL));
	CHECK(!poll(now + HRLOG_NO_CONTACT_S, 10, 0, 0, NULL));

	/* The next slot past the clock's end: not at once, but at its end. */
	CHECK(!poll(UINT32_MAX - 100, 0, 0, -1, NULL));
	CHECK(!poll(UINT32_MAX - 100, 10, 0, -1, NULL));
	CHECK(next(UINT32_MAX - 100, 10) == 100000);
	CHECK(!poll(UINT32_MAX - 1, 10, 0, -1, NULL));

	/* Readings taken elsewhere: in after the others, saved once. */
	int before = writes;
	uint32_t at[3] = { now + 1000, now + 1300, now + 1600 };
	uint8_t rates[3] = { 61, 64, 70 };
	hrlog_add(at, rates, 3);
	CHECK(writes == before + 1);
	uint32_t got_t[HRLOG_SAMPLES];
	uint8_t got_b[HRLOG_SAMPLES];
	unsigned got = hrlog_get(now + 1000, got_t, got_b, HRLOG_SAMPLES);
	CHECK(got == 3 && got_t[0] == now + 1000 && got_b[2] == 70);
	hrlog_add(at, rates, 0);
	CHECK(writes == before + 1);

	printf(failures ? "hrlog_test: %d failures\n" : "hrlog_test: ok\n", failures);
	return failures != 0;
}
