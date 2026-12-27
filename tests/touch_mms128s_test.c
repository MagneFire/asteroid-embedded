#include <stdio.h>
#include "check.h"
#include "input/touch_mms128s.c"

#define IRQ 5
#define SDA 6
#define SCL 7

static const struct board fake_board = { .name = "fake",
					 .touch_pins = { .i2c = { 2, SDA, SCL, 3, 0x48 },
							 .irq = IRQ,
							 .ldo = 15,
							 .ldo_uv = 3300000,
							 .ldo_io = 19,
							 .ldo_io_uv = 1800000 } };
const struct board *board = &fake_board;
struct fb fb = { .width = 320, .height = 320 };

static uint64_t us;
static void (*edge_fn)(unsigned n);
static bool irq_on, wakes_soc;

static struct {
	bool on, io, loading, loaded, busy;
	bool deaf;
	unsigned writes, writes_max;
	unsigned sets, power_ons;
	uint8_t select[3], mem[256][256];
	uint8_t packet[MMS128S_EVENT_LEN];
	unsigned size;
	uint32_t on_t, off_t;
} chip;

uint32_t time_us(void)
{
	return (uint32_t)(us += 2);
}

uint32_t time_ms(void)
{
	return (uint32_t)((us += 2) / 1000);
}

void delay_ms(uint32_t ms)
{
	us += ms * 1000;
}

bool batt_has_cable(void)
{
	return false;
}

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	if (regulator == 19) {
		CHECK(!chip.on && voltage_uv == 1800000);
		chip.io = true;
		return 0;
	}
	CHECK(chip.io && regulator == 15 && voltage_uv == 3300000);
	CHECK(time_ms() - chip.off_t >= POWER_OFF_MS);
	chip.on = true;
	chip.on_t = time_ms();
	chip.power_ons++;
	chip.loaded = chip.loading = chip.busy = false;
	chip.size = chip.sets = chip.writes = 0;
	memset(chip.mem, 0xee, sizeof chip.mem);
	return 0;
}

int regulator_disable(uint32_t regulator)
{
	if (regulator == 15) {
		chip.on = false;
		chip.off_t = time_ms();
	} else {
		CHECK(!chip.on);
		chip.io = false;
	}
	return 0;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	us += (wn + rn + 1) * 23;
	CHECK(bus == 2 && addr == 0x48 && wn);
	if (!chip.on)
		return -1;
	if (chip.busy) {
		chip.busy = false;
		return -1;
	}
	uint8_t *at = &chip.mem[chip.select[0]][chip.select[1]];
	switch (w[0]) {
	case 0xa0:
		CHECK(wn == 4 && w[1] == 0x22 && w[2] == 0x80 && time_ms() - chip.on_t >= 50);
		CHECK(chip.loading == (w[3] == 1) && !irq_on);
		chip.loading = !w[3];
		chip.loaded = chip.busy = w[3];
		return 0;
	case 0xa1:
		CHECK(wn == 4 && chip.loading);
		memcpy(chip.select, w + 1, 3);
		break;
	case 0xa2:
		CHECK(chip.loading && rn == chip.select[2]);
		memcpy(r, at, rn);
		return 0;
	case 0xa3:
		CHECK(chip.loading && wn - 1 == chip.select[2]);
		if (!(chip.deaf && chip.select[0] == 1 && chip.select[1] == 0x0c))
			memcpy(at, w + 1, wn - 1);
		chip.sets++;
		break;
	case 0x0f:
		r[0] = (uint8_t)chip.size;
		return 0;
	case 0x10:
		memcpy(r, chip.packet, rn);
		chip.size = 0;
		return 0;
	default:
		if (r)
			memset(r, 0x12, rn);
		return 0;
	}
	return chip.writes_max && ++chip.writes > chip.writes_max ? -2 : 0;
}

unsigned gpio_get(unsigned n)
{
	return n != IRQ || !chip.size;
}

void gpio_irq_config(unsigned n, unsigned type, void (*fn)(unsigned n))
{
	edge_fn = fn;
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	irq_on = enabled;
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
	CHECK(pin == IRQ && level != WAKE_PIN_HIGH);
	wakes_soc = level != WAKE_PIN_OFF;
}

static struct touch last;
static unsigned touches;

static void run(uint32_t ms)
{
	uint32_t end = time_ms() + ms;
	while ((int32_t)(end - time_ms()) > 0) {
		uint32_t t0 = time_ms(), next = touch_mms128s.next_ms();
		struct touch t;
		if (next == UINT32_MAX)
			return;
		us += next * 1000;
		t0 = time_ms();
		while (touch_mms128s.poll(&t)) {
			last = t;
			touches++;
		}
		CHECK(time_ms() - t0 < 50);
	}
}

static void finger(bool down, int x)
{
	memset(chip.packet, 0, sizeof chip.packet);
	chip.packet[0] = down ? 0x81 : 0x01;
	chip.packet[2] = (uint8_t)x;
	chip.size = MMS128S_EVENT_LEN;
	if (irq_on) {
		sched_begin();
		edge_fn(IRQ);
		CHECK(sched_pending());
	}
	run(5);
}

static bool configured(void)
{
	uint8_t set[MMS128S_ITEM_MAX + 1];
	for (unsigned i = 0; i < mms128s_config_n; i++) {
		const struct mms128s_item *it = &mms128s_config[i];
		unsigned len = mms128s_encode_item(it, set) - 1;
		if (memcmp(&chip.mem[it->category][it->offset], set + 1, len))
			return false;
	}
	return chip.loaded && chip.sets == mms128s_config_n;
}

static void starts(void)
{
	CHECK(touch_mms128s.init());
	CHECK(!irq_on);
	run(300);
	CHECK(configured() && irq_on && chip.power_ons == 1);
	CHECK(touch_mms128s.next_ms() == UINT32_MAX);
	finger(true, 10);
	CHECK(touches == 1 && last.event == TOUCH_DOWN && last.x == 10);
	finger(false, 10);
	CHECK(touches == 2 && last.event == TOUCH_UP);
}

static void sleeps(void)
{
	touch_mms128s.asleep(true, false);
	CHECK(!chip.on && !chip.io && !irq_on && !wakes_soc);
	CHECK(touch_mms128s.next_ms() == UINT32_MAX);
	touch_mms128s.asleep(false, true);
	CHECK(chip.on && !irq_on);
	run(300);
	CHECK(configured() && irq_on);

	touch_mms128s.asleep(true, false);
	touch_mms128s.asleep(false, true);
	run(60);
	CHECK(chip.loading && !irq_on);
	touch_mms128s.asleep(true, false);
	CHECK(!chip.on && touch_mms128s.next_ms() == UINT32_MAX);

	unsigned ons = chip.power_ons;
	touch_mms128s.asleep(false, true);
	run(60);
	touch_mms128s.asleep(true, true);
	run(300);
	CHECK(configured() && irq_on && wakes_soc && chip.power_ons == ons + 1);
	touches = 0;
	finger(true, 20);
	CHECK(touches == 1 && last.event == TOUCH_DOWN);
	touch_mms128s.asleep(false, true);
	CHECK(irq_on && chip.power_ons == ons + 1);

	touch_mms128s.asleep(true, true);
	finger(true, 21);
	CHECK(touches == 2 && last.event == TOUCH_UP);
	finger(false, 21);
	CHECK(touches == 2);
	finger(true, 22);
	CHECK(touches == 3 && last.event == TOUCH_DOWN);
	finger(false, 22);
	touch_mms128s.asleep(false, true);
}

static void restart_with(unsigned writes_max, bool deaf)
{
	touch_mms128s.asleep(true, false);
	chip.writes_max = writes_max;
	chip.deaf = deaf;
	chip.power_ons = 0;
	touch_mms128s.asleep(false, true);
	run(600000);
}

static void fails_to_start(void)
{
	restart_with(100, false);
	CHECKF(chip.power_ons == STARTS_MAX, "%u starts", chip.power_ons);
	CHECK(!chip.on && !irq_on && touch_mms128s.next_ms() == UINT32_MAX);
	touch_mms128s.asleep(true, true);
	CHECK(!chip.on);
	chip.writes_max = 0;
	touch_mms128s.asleep(false, true);
	run(300);
	CHECK(configured() && irq_on);

	restart_with(0, true);
	CHECKF(chip.power_ons == STARTS_MAX, "%u starts", chip.power_ons);
	CHECK(chip.on && irq_on && mismatches == 1 && !start_fails);
}

int main(void)
{
	starts();
	sleeps();
	fails_to_start();
	if (failures)
		printf("touch_mms128s_test: %d failures\n", failures);
	return failures != 0;
}
