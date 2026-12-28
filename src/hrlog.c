/* The heart rate now and then: at each whole interval of the clock the
 * sensor goes on until a reading can be kept, or for HRLOG_TIMEOUT_S
 * without one (HRLOG_NO_CONTACT_S if it finds no skin), and off again.
 * The last HRLOG_SAMPLES readings are kept, a day of them at 10
 * minutes, and saved with each new one. */
#include <string.h>
#include "asteroid.h"
#include "storage/storage.h"
#include "hrlog.h"

#define KV_HRLOG "hr.log"

static struct saved {
	uint16_t next, count;
	uint32_t times[HRLOG_SAMPLES];
	uint8_t bpm[HRLOG_SAMPLES];
} saved;

/* next_at and the readings are clock (RTC) times; the measurement's own
 * durations are on the monotonic clock, so a clock set from the phone
 * neither ends one early nor stretches it. */
static uint32_t next_at, started_ms, last_interval_min, bare_since_ms;
static bool measuring, bare;

void hrlog_init(void)
{
	if (kv_get(KV_HRLOG, &saved, sizeof saved) != (int)sizeof saved ||
	    saved.next >= HRLOG_SAMPLES || saved.count > HRLOG_SAMPLES)
		memset(&saved, 0, sizeof saved);
	next_at = 0;
	measuring = false;
}

static void put(uint32_t rtc, uint32_t bpm)
{
	saved.times[saved.next] = rtc;
	saved.bpm[saved.next] = bpm > 255 ? 255 : (uint8_t)bpm;
	saved.next = (saved.next + 1) % HRLOG_SAMPLES;
	if (saved.count < HRLOG_SAMPLES)
		saved.count++;
}

static void record(uint32_t rtc, uint32_t bpm)
{
	put(rtc, bpm);
	kv_set(KV_HRLOG, &saved, sizeof saved);
}

uint32_t hrlog_get_last(void)
{
	return saved.count ? saved.times[(saved.next + HRLOG_SAMPLES - 1) % HRLOG_SAMPLES] : 0;
}

void hrlog_add(const uint32_t *t, const uint8_t *bpm, unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		put(t[i], bpm[i]);
	if (n)
		kv_set(KV_HRLOG, &saved, sizeof saved);
}

static bool bare_out(uint32_t now_ms)
{
	return bare && now_ms - bare_since_ms >= HRLOG_NO_CONTACT_S * 1000u;
}

/* The next whole interval after rtc, UINT32_MAX past the clock's end. */
static uint32_t slot_after(uint32_t rtc, unsigned interval_min)
{
	uint64_t period = (uint64_t)interval_min * 60, slot = ((uint64_t)rtc / period + 1) * period;
	return slot > UINT32_MAX ? UINT32_MAX : (uint32_t)slot;
}

bool hrlog_poll(uint32_t now_ms, uint32_t rtc, unsigned interval_min, uint32_t steady_bpm,
		int contact, bool *no_contact)
{
	if (no_contact)
		*no_contact = false;
	if (!interval_min) {
		measuring = false;
		bare = false;
		next_at = 0;
		return false;
	}
	uint32_t slot = slot_after(rtc, interval_min);
	/* First use, a new interval or the clock set back. */
	if (!next_at || last_interval_min != interval_min || next_at > slot)
		next_at = slot;
	last_interval_min = interval_min;
	if (!measuring && rtc >= next_at) {
		measuring = true;
		started_ms = now_ms;
		bare = false;
	}
	if (!measuring || contact != 0) {
		bare = false;
	} else if (!bare) {
		bare = true;
		bare_since_ms = now_ms;
	}
	uint32_t took = (now_ms - started_ms) / 1000;
	if (measuring && (steady_bpm || took >= HRLOG_TIMEOUT_S || bare_out(now_ms))) {
		if (steady_bpm) {
			record(rtc, steady_bpm);
			log_printf("hr: %lu bpm after %lu s\n", steady_bpm, took);
		} else if (bare_out(now_ms)) {
			log_printf("hr: no contact for %lu s\n", (now_ms - bare_since_ms) / 1000);
			if (no_contact)
				*no_contact = true;
		} else {
			log_printf("hr: no reading in %lu s\n", took);
		}
		bare = false;
		measuring = false;
		next_at = slot;
	}
	return measuring;
}

uint32_t hrlog_get_next_ms(uint32_t now_ms, uint32_t rtc, unsigned interval_min)
{
	if (!interval_min)
		return UINT32_MAX;
	if (measuring) {
		uint32_t next = ms_left(started_ms, HRLOG_TIMEOUT_S * 1000u, now_ms);
		if (bare && ms_left(bare_since_ms, HRLOG_NO_CONTACT_S * 1000u, now_ms) < next)
			next = ms_left(bare_since_ms, HRLOG_NO_CONTACT_S * 1000u, now_ms);
		return next;
	}
	uint32_t at = next_at ? next_at : slot_after(rtc, interval_min);
	if (at <= rtc)
		return 0;
	return at - rtc >= UINT32_MAX / 1000 ? UINT32_MAX : (at - rtc) * 1000;
}

unsigned hrlog_get(uint32_t since, uint32_t *t, uint8_t *bpm, unsigned max)
{
	unsigned n = 0;
	for (unsigned i = 0; i < saved.count && n < max; i++) {
		unsigned k = (saved.next + HRLOG_SAMPLES - saved.count + i) % HRLOG_SAMPLES;
		if (saved.times[k] < since)
			continue;
		t[n] = saved.times[k];
		bpm[n++] = saved.bpm[k];
	}
	return n;
}
