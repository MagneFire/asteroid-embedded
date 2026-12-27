/* Sturgeon's sensor hub driver against a fake MCU on the host: the
 * barometer readings it keeps while the watch sleeps come out with their
 * times and the steps of motion health, also once its FIFO ran over,
 * and every request waits for the reply to the one before. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "sensors/floors.h"
#include "sensors/hub.h"
#include "storage/emmc.h"
#include "storage/ext4.h"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static const struct board fake_board = {
	.hub = &hub_stm32,
	.hub_pins = { .wake_mcu = 62, .mcu_wake = 65, .ap_status = 108, .mcu_status = 114 },
};
/* An MCU asleep says so on 114 and misses frames until 62 wakes it, 30 ms
 * after 114 rises; a deaf one does not wake. */
static bool mcu_stopped, mcu_deaf, wake_high;
static uint32_t mcu_ready_ms;
static unsigned frames_missed, health_asks;
const struct board *board = &fake_board;

static uint32_t now_ms;
#define T0 1800000000u

uint32_t time_ms(void)
{
	return now_ms;
}

/* The clock as set, rtc_off from the world's. */
static int32_t rtc_off;

uint32_t rtc_read(void)
{
	return T0 + now_ms / 1000 + (uint32_t)rtc_off;
}

static uint32_t world(void)
{
	return T0 + now_ms / 1000;
}

void delay_ms(uint32_t ms)
{
	now_ms += ms;
}

void log_printf(const char *fmt, ...)
{
}

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
}

void gpio_set(unsigned n, unsigned v)
{
	if (n != 62)
		return;
	wake_high = v;
	if (v && mcu_stopped && !mcu_deaf) {
		mcu_stopped = false;
		mcu_ready_ms = now_ms + 30;
	}
}

unsigned gpio_get(unsigned n)
{
	return n == 114 && !mcu_stopped;
}

void wake_pin(unsigned pin, bool on, bool high)
{
}

int emmc_part_scan(void)
{
	return -1;
}

unsigned emmc_part_count(void)
{
	return 0;
}

int emmc_part_find(const char *name, uint32_t *first, uint32_t *count)
{
	return -1;
}

int ext4_open_lba(struct ext4 *fs, const char *name, uint32_t first, uint32_t sectors)
{
	return -1;
}

int ext4_lookup(struct ext4 *fs, const char *path, struct ext4_inode *in)
{
	return -1;
}

int ext4_read(struct ext4 *fs, const struct ext4_inode *in, uint64_t off, void *buf, uint32_t len)
{
	return -1;
}

int uart_init(unsigned uart, unsigned first_gpio, unsigned func, uint32_t baud, bool flow)
{
	return 0;
}

void uart_stats(unsigned uart, uint32_t *rx, uint32_t *tx, uint32_t *errors)
{
	*rx = *tx = *errors = 0;
}

uint32_t hub_steps(void)
{
	return HUB_NONE;
}

bool hub_walking(void)
{
	return false;
}

bool hub_pressure_start(void)
{
	return false;
}

bool hub_pressure(int32_t *p)
{
	return false;
}

unsigned hub_climbs(struct hub_climb *c, unsigned max)
{
	return 0;
}

bool hub_has_climbs(void)
{
	return true;
}

void steps_floors(uint32_t n)
{
}

/* The world: 1000 hPa, a metre up is 0.12 hPa, and the height and the
 * steps at each second. */
#define BASE (1000 * 2048)
static int32_t height_cm(uint32_t t);

static int32_t pressure(uint32_t t)
{
	return BASE - height_cm(t) * 246 / 100;
}

/* Climbs of 9.9 m and walks of 2 steps a second, one after another. */
static struct {
	uint32_t from, to;
} climbs[12], walks[12];

static unsigned n_climbs, n_walks;

static int32_t height_cm(uint32_t t)
{
	int32_t h = 0;
	for (unsigned i = 0; i < n_climbs; i++)
		if (t >= climbs[i].to)
			h += 990;
		else if (t > climbs[i].from)
			h += (int32_t)((t - climbs[i].from) * 990 /
				       (climbs[i].to - climbs[i].from));
	return h;
}

static uint32_t steps_total(uint32_t t)
{
	uint32_t n = 0;
	for (unsigned i = 0; i < n_walks; i++)
		if (t > walks[i].from)
			n += 2 * ((t < walks[i].to ? t : walks[i].to) - walks[i].from);
	return n;
}

static void tell_asleep(bool asleep)
{
	struct device_state now = { .awake = !asleep, .screen = DEVICE_SCREEN_ON },
			    was = { .awake = asleep, .screen = DEVICE_SCREEN_ON };
	hub_stm32.device_changed(now, was);
}

static void climb(uint32_t from, uint32_t to)
{
	climbs[n_climbs].from = from;
	climbs[n_climbs++].to = to;
}

static void walk(uint32_t from, uint32_t to)
{
	walks[n_walks].from = from;
	walks[n_walks++].to = to;
}

/* The fake MCU: answers each request at once, keeps the barometer's
 * readings as the real one does, its ring broken past 50 the same way,
 * and a motion health record for each minute. */
static uint8_t rx[8192];
static unsigned rx_len, rx_at, writes, overlaps;
static bool baro_active;
static uint32_t baro_act, baro_act_ms, baro_period;
static uint32_t health_t;
/* The AP awake on gpio 108 and nothing changed: the MCU sends no record. */
static bool no_records;

static uint16_t crc16(const uint8_t *p, unsigned n)
{
	uint16_t c = 0xffff;
	while (n--) {
		c ^= *p++;
		for (int i = 0; i < 8; i++)
			c = c & 1 ? (c >> 1) ^ 0x8408 : c >> 1;
	}
	return c;
}

static void put(uint8_t c)
{
	if (c == 0x7d || c == 0x7e) {
		rx[rx_len++] = 0x7d;
		c ^= 0x20;
	}
	rx[rx_len++] = c;
}

static void answer(const uint8_t *p, unsigned n)
{
	uint16_t c = crc16(p, n) ^ 0xffff;
	for (unsigned i = 0; i < n; i++)
		put(p[i]);
	put((uint8_t)c);
	put((uint8_t)(c >> 8));
	rx[rx_len++] = 0x7e;
}

static void status(const uint8_t *m, uint8_t st)
{
	uint8_t r[5] = { m[0], 1, m[2], m[3], st };
	answer(r, 5);
}

static uint32_t mcu_lost, flush_late_ms, held_until;
/* A set time while motion health still runs on the old clock. */
static bool health_on;
static unsigned time_with_health;

static void flush_pressure(void)
{
	uint32_t ticks = baro_active ? (now_ms - baro_act_ms) / 1000 / baro_period : 0;
	uint32_t n = ticks < 50 ? ticks : 50;
	if (ticks > 50)
		mcu_lost += ticks - 49;
	uint8_t r[8] = { 1, 1, 0x16, 4, (uint8_t)n, 0, n ? 0 : 1, 0 };
	answer(r, 8);
	if (!n)
		return;
	uint8_t e[4 + 200] = { 1, 2, 0x16, 0x10 };
	for (uint32_t i = 0; i < n; i++) {
		/* Past 50 the newest 49 in order, then the oldest kept. */
		uint32_t k = ticks <= 50 ? i + 1 : i < 49 ? ticks - 48 + i : ticks - 49;
		uint32_t v = (uint32_t)pressure(baro_act + k * baro_period);
		memcpy(e + 4 + 4 * i, &v, 4);
	}
	answer(e, 4 + 4 * n);
}

/* The records by the MCU's clock, mcu_off from the world's: the count
 * and status first, then frames of 32, the last sent twice when full. */
static int32_t mcu_off;

static void flush_health(void)
{
	uint32_t now = world();
	uint32_t count = 0;
	if (no_records)
		health_t = now;
	for (uint32_t h = health_t; h / 60 * 60 + 59 <= now; h = h / 60 * 60 + 60)
		count++;
	uint8_t r[8] = { 1, 1, 0x40, 4, (uint8_t)count, (uint8_t)(count >> 8), count ? 0 : 1, 0 };
	answer(r, 8);
	uint8_t e[4 + 16 * 32] = { 1, 2, 0x40, 0x10 };
	unsigned k = 0;
	for (; health_t / 60 * 60 + 59 <= now; health_t = health_t / 60 * 60 + 60) {
		uint32_t ts = health_t / 60 * 60 + 59;
		int16_t st = (int16_t)(steps_total(ts) - steps_total(ts - 60));
		uint32_t mts = ts + (uint32_t)mcu_off;
		memset(e + 4 + 16 * k, 0, 16);
		memcpy(e + 4 + 16 * k, &mts, 4);
		memcpy(e + 4 + 16 * k + 4, &st, 2);
		if (++k == 32) {
			answer(e, 4 + 16 * k);
			k = 0;
		}
	}
	if (k)
		answer(e, 4 + 16 * k);
	else if (count)
		answer(e, 4 + 16 * 32);
}

static void request(const uint8_t *m, unsigned n)
{
	if (rx_at < rx_len)
		overlaps++;
	if (m[0] == 0) {
		uint8_t r[3] = { 0, 1, 0 };
		answer(r, 3);
	} else if (m[2] == 0x0f) {
		uint8_t r[53] = { 1, 1, 0x0f, 0, '1', '1' };
		answer(r, 53);
	} else if (m[2] == 0x16 && m[3] == 3) {
		memcpy(&baro_period, m + 4, 4);
		baro_period /= 1000;
		status(m, 0);
	} else if (m[2] == 0x16 && m[3] <= 1) {
		baro_active = m[3] == 0;
		baro_act = world();
		baro_act_ms = now_ms;
		status(m, 0);
	} else if (m[2] == 0x16 && m[3] == 4) {
		held_until = now_ms + flush_late_ms;
		flush_pressure();
	} else if (m[2] == 0x40 && m[3] == 4) {
		health_asks++;
		flush_health();
	} else if (m[2] == 0x40 && m[3] <= 1) {
		health_on = m[3] == 0;
		status(m, 0);
	} else if (m[2] == 0x0c) {
		time_with_health += health_on;
		uint64_t ms;
		memcpy(&ms, m + 4, 8);
		mcu_off = (int32_t)(uint32_t)(ms / 1000 - world());
		status(m, 0);
	} else {
		status(m, 0);
	}
}

int uart_write(unsigned uart, const uint8_t *p, unsigned n)
{
	uint8_t m[64];
	unsigned k = 0;
	writes++;
	if (mcu_stopped || now_ms < mcu_ready_ms) {
		frames_missed++;
		return 0;
	}
	for (unsigned i = 0; i < n && p[i] != 0x7e; i++)
		m[k++] = p[i] == 0x7d ? p[++i] ^ 0x20 : p[i];
	request(m, k - 2);
	return 0;
}

/* A frame a poll, as they come over the wire; a flush's answer
 * flush_late_ms after it was asked. */
static bool read_this_poll;

unsigned uart_read(unsigned uart, uint8_t *p, unsigned n)
{
	if (read_this_poll || (int32_t)(now_ms - held_until) < 0)
		return 0;
	unsigned k = rx_len - rx_at < n ? rx_len - rx_at : n;
	for (unsigned i = 0; i < k; i++)
		if (rx[rx_at + i] == 0x7e) {
			k = i + 1;
			read_this_poll = true;
			break;
		}
	memcpy(p, rx + rx_at, k);
	rx_at += k;
	if (rx_at == rx_len)
		rx_at = rx_len = 0;
	return k;
}

/* Polls for ms, as the main loop does. */
static void run(uint32_t ms)
{
	for (uint32_t end = now_ms + ms; now_ms < end; now_ms += 10) {
		read_this_poll = false;
		hub_stm32.poll();
	}
}

/* The floors from what the driver gives, each pass of the floors task. */
static struct floors f;
static unsigned floors, taken;
static uint32_t last_w, max_lag;
/* A set time at jump_w: readings from before it have old_off's times. */
static uint32_t jump_w;
static int32_t old_off;

static void take(void)
{
	struct hub_climb c[8];
	for (unsigned k; (k = hub_stm32.climbs(c, 8));)
		for (unsigned i = 0; i < k; i++, taken++) {
			/* At its own time, never the stale one past the ring. */
			uint32_t t = T0 + (c[i].time_ms - T0 * 1000u) / 1000;
			uint32_t w = t - (uint32_t)old_off;
			if (!jump_w || w > jump_w || jump_w - w > 1500)
				w = t - (uint32_t)rtc_off;
			CHECK(c[i].pressure == pressure(w));
			if (world() - w > max_lag)
				max_lag = world() - w;
			CHECK(!taken || w - last_w >= FLOORS_MS / 1000);
			last_w = w;
			floors += floors_feed(&f, c[i].time_ms, c[i].pressure, c[i].steps);
		}
}

static void set_clock(int32_t off)
{
	jump_w = world();
	old_off = rtc_off;
	rtc_off = off;
	hub_stm32.set_time();
}

int main(void)
{
	hub_stm32.init();
	run(1000);
	uint32_t ready = rtc_read();
	health_t = ready;
	CHECK(baro_active && baro_period == 15);

	/* Awake, the floors task every 15 s: three floors up the stairs. */
	walk(ready + 60, ready + 300);
	climb(ready + 120, ready + 240);
	for (unsigned i = 0; i < 40; i++) {
		run(15000);
		take();
	}
	CHECK(floors == 3);
	/* A fetch on the task's 15 s comes just before the fourth reading,
	 * which the restart drops: three a minute. */
	CHECK(taken >= 27);
	CHECK(overlaps == 0);

	/* A flush answered late, up the stairs: each reading still at its
	 * own time. */
	flush_late_ms = 900;
	uint32_t start = rtc_read();
	walk(start, start + 300);
	climb(start + 30, start + 270);
	floors = 0;
	for (unsigned i = 0; i < 24; i++) {
		run(15000 + 70 * i);
		take();
	}
	CHECK(floors == 3);
	flush_late_ms = 0;

	/* Asleep for 20 min, the FIFO past its 50: the stairs in the last
	 * minutes still count, from the 49 newest. */
	start = rtc_read();
	walk(start + 900, start + 1200);
	climb(start + 960, start + 1080);
	floors = 0;
	run(1200000);
	take();
	run(1000);
	take();
	run(300000);
	take();
	CHECK(floors == 3);
	CHECK(overlaps == 0);

	/* A lift: the same rise without steps. */
	start = rtc_read();
	climb(start + 30, start + 60);
	floors = 0;
	for (unsigned i = 0; i < 20; i++) {
		run(15000);
		take();
	}
	CHECK(floors == 0);

	/* Asleep, the floors task only on its own wake every 10 minutes, the
	 * first at any time after the last fetch: no reading is lost, one
	 * fetch a wake, and stairs climbed asleep still count. */
	tell_asleep(true);
	no_records = false;
	run(270000);
	start = rtc_read();
	walk(start + 120, start + 420);
	climb(start + 180, start + 300);
	floors = 0;
	uint32_t lost = mcu_lost;
	unsigned w = writes;
	for (unsigned i = 0; i < 3; i++) {
		take();
		run(600000);
	}
	take();
	run(1000);
	CHECK(mcu_lost == lost);
	CHECK(writes - w <= 4 * 5);
	tell_asleep(false);
	for (unsigned i = 0; i < 20; i++) {
		run(15000);
		take();
	}
	CHECK(floors == 3);
	CHECK(overlaps == 0);

	/* Heart rate, the accelerometer and the clock while a fetch waits for
	 * its answers: they wait their turn, and the floors go on. */
	start = rtc_read();
	walk(start + 30, start + 330);
	climb(start + 60, start + 180);
	floors = 0;
	for (unsigned i = 0; i < 24; i++) {
		run(15000);
		take();
		hub_stm32.heart_rate_set_enabled(i % 2);
		hub_stm32.accel_set_enabled(i % 2);
		if (i == 9)
			hub_stm32.set_time();
	}
	hub_stm32.heart_rate_set_enabled(false);
	hub_stm32.accel_set_enabled(false);
	run(1000);
	CHECK(overlaps == 0);
	CHECK(floors >= 2);

	/* Wakes while the fetch waits for its answers: the wake's flush
	 * waits its turn. */
	for (unsigned i = 0; i < 7000; i++) {
		hub_stm32.power_collapse(true);
		tell_asleep(true);
		run(10);
		tell_asleep(false);
		hub_stm32.power_collapse(false);
		run(10);
		take();
	}
	run(1000);
	CHECK(overlaps == 0);

	/* Still on USB: no records, and the readings go out within a
	 * minute or two instead of after five. */
	no_records = true;
	for (unsigned i = 0; i < 20; i++) {
		run(15000);
		take();
	}
	unsigned before = taken;
	max_lag = 0;
	for (unsigned i = 0; i < 20; i++) {
		run(15000);
		take();
	}
	CHECK(taken - before >= 14);
	CHECK(max_lag <= 120);
	CHECK(overlaps == 0);
	no_records = false;

	/* The clock set an hour on, then back, each mid-walk: the readings
	 * before keep their times and steps, none twice, and the stairs
	 * after still count. */
	for (int dir = 1; dir >= -1; dir -= 2) {
		start = world();
		walk(start + 30, start + 400);
		climb(start + 200, start + 320);
		floors = 0;
		before = taken;
		for (unsigned i = 0; i < 32; i++) {
			run(15000);
			take();
			if (i == 6)
				set_clock(dir > 0 ? 3600 : 0);
		}
		CHECK(floors == 3);
		CHECK(taken - before >= 20);
		CHECK(overlaps == 0);
	}
	jump_w = 0;

	/* Asleep, stairs up to the floors task's wake, the last of them in
	 * the minute it wakes in: those readings wait for that minute's steps
	 * from the next fetch. */
	tell_asleep(true);
	run(600000);
	take();
	while (world() % 60 != 40)
		run(1000);
	start = world();
	take();
	walk(start + 600 - 170, start + 600 + 120);
	climb(start + 600 - 150, start + 600 - 20);
	floors = 0;
	run(600000);
	take();
	run(600000);
	take();
	tell_asleep(false);
	for (unsigned i = 0; i < 20; i++) {
		run(15000);
		take();
	}
	CHECK(floors == 3);
	CHECK(overlaps == 0);

	CHECK(time_with_health == 0);
	/* The screen on with the MCU asleep: woken first, the flush is taken. */
	tell_asleep(true);
	run(1000);
	mcu_stopped = true;
	unsigned asks = health_asks;
	tell_asleep(false);
	run(1000);
	CHECK(!mcu_stopped && frames_missed == 0 && health_asks == asks + 1 && !wake_high);
	/* One that does not wake still gets the frame after 30 ms. */
	tell_asleep(true);
	run(1000);
	mcu_stopped = mcu_deaf = true;
	tell_asleep(false);
	run(1000);
	CHECK(frames_missed == 1 && !wake_high);
	mcu_stopped = mcu_deaf = false;
	run(2000);
	/* Before midnight the app takes the steps, also asleep. */
	CHECK(hub_stm32.flush_steps != NULL);

	printf(failures ? "stm32_hub_test: %d failures\n" : "stm32_hub_test: ok\n", failures);
	return failures != 0;
}
