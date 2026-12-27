#include <string.h>
#include "asteroid.h"
#include "sched.h"
#include "display/display.h"
#include "input/mms128s.h"
#include "input/stroke.h"
#include "input/touch.h"

#define BUS      (board->touch_pins.i2c.bus)
#define ADDR     (board->touch_pins.i2c.addr)
#define GPIO_IRQ (board->touch_pins.irq)
#define BUS_HZ   400000

#define IO_TO_ANALOG_MS 3
#define POWER_OFF_MS    30
#define PROBE_MS        25
#define PROBE_TRIES     5
#define POWER_ON_MS     50
#define LOAD_SLICE_US   8000
#define ANSWER_MS       100 /* refuses the first read after the settings */
#define STARTS_MAX      5
#define NOT_READY_MAX   5
#define BAD_ID_TRIES    5

#define FAILS_MAX          3
#define RESTART_GAP_MS     1000
#define RESTART_GAP_MAX_MS 64000

#define QUEUE_LEN 8

static volatile bool attention;
static bool present, asleep, off, starting, loading, loaded, cable_in, noise;
static uint32_t start_t, load_t, loaded_t, cut_t;
static unsigned item, mismatches, start_fails;
static struct mms128s_follow follow;
static struct touch queue[QUEUE_LEN];
static unsigned q_head, q_tail, not_ready;
static uint32_t attentions, errors, dropped, restarts;
static unsigned fails;
static bool restart_due;
static const char *fault;
static uint32_t restart_t, restart_gap;
static struct stroke fake;

static void line_low(unsigned pin)
{
	attentions++;
	attention = true;
	sched_irq();
}

static int rd(uint8_t reg, uint8_t *buf, unsigned n)
{
	return i2c_xfer(BUS, ADDR, &reg, 1, buf, n);
}

static int wr(uint8_t reg, uint8_t val)
{
	uint8_t b[2] = { reg, val };
	return i2c_xfer(BUS, ADDR, b, 2, NULL, 0);
}

static void line_on(bool on)
{
	gpio_irq_set_enabled(GPIO_IRQ, on);
	wake_pin(GPIO_IRQ, on, false);
}

static void wait_ms(uint32_t ms)
{
	for (; ms; ms -= ms < 10 ? ms : 10) {
		delay_ms(ms < 10 ? ms : 10);
		wdt_feed();
	}
}

static void push(enum touch_event ev, int x, int y)
{
	unsigned next = (q_head + 1) % QUEUE_LEN;
	if (next == q_tail) {
		dropped++;
		return;
	}
	queue[q_head] = (struct touch){ ev, x, y, ev == TOUCH_DOWN || ev == TOUCH_MOVE, time_ms() };
	q_head = next;
}

static void release(void)
{
	if (follow.id >= 0)
		push(TOUCH_UP, follow.x, follow.y);
	mms128s_follow_reset(&follow);
}

static void power(bool on)
{
	const struct board *b = board;
	if (!on) {
		regulator_disable(b->touch_pins.ldo);
		regulator_disable(b->touch_pins.ldo_io);
		/* The pads' pull-ups would feed the unpowered controller and spoil its reset. */
		gpio_config(b->touch_pins.i2c.sda, b->touch_pins.i2c.func, GPIO_INPUT,
			    GPIO_PULL_NONE, 2);
		gpio_config(b->touch_pins.i2c.scl, b->touch_pins.i2c.func, GPIO_INPUT,
			    GPIO_PULL_NONE, 2);
		return;
	}
	if (regulator_enable(b->touch_pins.ldo_io, b->touch_pins.ldo_io_uv))
		log_printf("touch: ldo %u on not acknowledged\n", b->touch_pins.ldo_io);
	wait_ms(IO_TO_ANALOG_MS);
	if (regulator_enable(b->touch_pins.ldo, b->touch_pins.ldo_uv))
		log_printf("touch: ldo %u on not acknowledged\n", b->touch_pins.ldo);
}

/* Before the supply drops, so a brown-out cannot touch the flash. */
static void power_off(void)
{
	wr(MMS128S_REG_ERASE_DEF, 1);
	power(false);
	off = true;
	cut_t = time_ms();
}

static void power_on(void)
{
	uint32_t gone = time_ms() - cut_t;
	if (gone < POWER_OFF_MS)
		wait_ms(POWER_OFF_MS - gone);
	power(true);
	off = false;
}

static void begin_start(void)
{
	line_on(false);
	attention = false;
	starting = true;
	loading = loaded = false;
	start_t = time_ms();
}

static void fail(const char *why, bool now)
{
	fault = why;
	if (++fails >= FAILS_MAX || now)
		restart_due = true;
}

static void good(void)
{
	fails = 0;
	restart_gap = 0;
}

static void start_failed(const char *why)
{
	starting = false;
	errors++;
	if (++start_fails < STARTS_MAX) {
		fail(why, true);
		return;
	}
	log_printf("touch: %s, off until the next wake after %u starts\n", why, start_fails);
	power_off();
}

static int load_cmd(bool start)
{
	uint8_t b[MMS128S_CMD_LEN];
	mms128s_load_cmd(start, b);
	return i2c_xfer(BUS, ADDR, b, sizeof b, NULL, 0);
}

static bool load_item(const struct mms128s_item *it)
{
	uint8_t select[MMS128S_CMD_LEN], set[MMS128S_ITEM_MAX + 1], got[MMS128S_ITEM_MAX];
	mms128s_item_select(it, select);
	unsigned len = mms128s_encode_item(it, set);
	if (i2c_xfer(BUS, ADDR, select, sizeof select, NULL, 0) ||
	    i2c_xfer(BUS, ADDR, set, len, NULL, 0))
		return false;
	if (i2c_xfer(BUS, ADDR, select, sizeof select, NULL, 0) ||
	    rd(MMS128S_REG_GET, got, it->size) || memcmp(got, set + 1, it->size))
		mismatches++;
	return true;
}

static bool load(void)
{
	if (!loading) {
		loading = true;
		item = mismatches = 0;
		load_t = time_ms();
		if (load_cmd(true)) {
			start_failed("no answer after power on");
			return false;
		}
	}
	for (uint32_t t0 = time_us(); item < mms128s_config_n; item++) {
		if (time_us() - t0 >= LOAD_SLICE_US)
			return false;
		if (!load_item(&mms128s_config[item])) {
			log_printf("touch: setting %u of %u not written\n", item, mms128s_config_n);
			start_failed("a failed setting");
			return false;
		}
	}
	if (load_cmd(false)) {
		start_failed("a failed end of the settings");
		return false;
	}
	uint32_t now = time_ms();
	log_printf("touch: %u settings loaded, %u read back wrong, %lu ms, %lu after power on\n",
		   item, mismatches, now - load_t, now - start_t);
	if (mismatches && start_fails + 1 < STARTS_MAX) {
		start_failed("settings read back wrong");
		return false;
	}
	loaded = true;
	loaded_t = now;
	return true;
}

static void start_poll(void)
{
	if (!starting || time_ms() - start_t < POWER_ON_MS || (!loaded && !load()))
		return;
	uint8_t size;
	if (rd(MMS128S_REG_SIZE, &size, 1)) {
		if (time_ms() - loaded_t >= ANSWER_MS)
			start_failed("no answer after the settings");
		return;
	}
	starting = false;
	start_fails = 0;
	if (cable_in && wr(MMS128S_REG_TA, MMS128S_TA_ON))
		errors++;
	if (cable_in && noise && wr(MMS128S_REG_NOISE, MMS128S_NOISE_ON))
		errors++;
	line_on(true);
	attention = !gpio_get(GPIO_IRQ);
}

static void restart_poll(void)
{
	if (!restart_due || off || starting || time_ms() - restart_t < restart_gap)
		return;
	log_printf("touch: restart %lu after %s (%u in a row, errors %lu, dropped %lu)\n",
		   restarts + 1, fault, fails, errors, dropped);
	line_on(false);
	release();
	power_off();
	power_on();
	restarts++;
	restart_t = time_ms();
	restart_gap = !restart_gap                         ? RESTART_GAP_MS :
		      restart_gap * 2 > RESTART_GAP_MAX_MS ? RESTART_GAP_MAX_MS :
							     restart_gap * 2;
	restart_due = false;
	fails = 0;
	not_ready = 0;
	begin_start();
}

static void ta_poll(void)
{
	bool cable = batt_has_cable();
	if (cable == cable_in)
		return;
	if (wr(MMS128S_REG_TA, cable ? MMS128S_TA_ON : MMS128S_TA_OFF)) {
		errors++;
		fail("a failed charger write", false);
		return;
	}
	cable_in = cable;
	if (cable && noise && wr(MMS128S_REG_NOISE, MMS128S_NOISE_ON))
		errors++;
	if (!cable && noise) {
		noise = false;
		wr(MMS128S_REG_NOISE, MMS128S_NOISE_OFF);
		log_printf("touch: noise mode off\n");
	}
}

static void read_packet(void)
{
	bool low = !gpio_get(GPIO_IRQ);
	if (!attention && !low)
		return;
	attention = false;
	uint8_t size;
	if (rd(MMS128S_REG_SIZE, &size, 1)) {
		errors++;
		fail("i2c errors", false);
		attention = !gpio_get(GPIO_IRQ);
		return;
	}
	switch (mms128s_size(size)) {
	case MMS128S_SIZE_NONE:
		if (low && ++not_ready >= NOT_READY_MAX) {
			not_ready = 0;
			fail("the line held low", false);
		}
		attention = !gpio_get(GPIO_IRQ);
		return;
	case MMS128S_SIZE_NOT_READY:
		if (++not_ready < NOT_READY_MAX) {
			attention = true;
			return;
		}
		not_ready = 0;
		dropped++;
		fail("a packet never ready", false);
		return;
	case MMS128S_SIZE_BAD:
		dropped++;
		fail("a bad packet size", true);
		return;
	case MMS128S_SIZE_OK:
		break;
	}
	not_ready = 0;
	uint8_t buf[MMS128S_PACKET_MAX];
	struct mms128s_packet p;
	for (unsigned i = 0; i < BAD_ID_TRIES; i++) {
		if (rd(MMS128S_REG_EVENTS, buf, size)) {
			errors++;
			fail("i2c errors", false);
			attention = !gpio_get(GPIO_IRQ);
			return;
		}
		mms128s_parse(buf, size, &p);
		if (p.kind != MMS128S_BAD_ID)
			break;
	}
	switch (p.kind) {
	case MMS128S_NOISE:
		good();
		if (!noise)
			log_printf("touch: noise mode on (%02x)\n", buf[1]);
		noise = true;
		if (wr(MMS128S_REG_NOISE, MMS128S_NOISE_ON))
			errors++;
		break;
	case MMS128S_FAULT:
		fail("a fault packet", true);
		return;
	case MMS128S_BAD_ID:
		dropped++;
		release();
		fail("a bad finger id", false);
		break;
	case MMS128S_FINGERS: {
		good();
		struct touch out[MMS128S_OUT_MAX];
		unsigned n = mms128s_follow(&follow, &p, out);
		for (unsigned i = 0; i < n; i++)
			push(out[i].event, out[i].x, out[i].y);
		break;
	}
	}
	if (!gpio_get(GPIO_IRQ))
		attention = true;
}

static bool mms_poll(struct touch *t)
{
	if (present) {
		restart_poll();
		start_poll();
		if (!off && !starting && !restart_due) {
			ta_poll();
			read_packet();
		}
	}
	if (fake.active) {
		struct touch f;
		if (stroke_next(&fake, time_ms(), &f))
			push(f.event, f.x, f.y);
	}
	if (q_tail == q_head)
		return false;
	*t = queue[q_tail];
	q_tail = (q_tail + 1) % QUEUE_LEN;
	return true;
}

static void mms_asleep(bool on, bool wakes)
{
	if (!present || on == asleep)
		return;
	asleep = on;
	if (on && wakes && !off) {
		if (follow.id >= 0)
			push(TOUCH_UP, follow.x, follow.y);
		mms128s_follow_drop(&follow);
	} else if (on && !off) {
		line_on(false);
		attention = starting = restart_due = false;
		fails = not_ready = 0;
		release();
		power_off();
	} else if (!on && off) {
		start_fails = 0;
		restart_gap = 0;
		power_on();
		begin_start();
	}
}

static uint32_t mms_next_ms(void)
{
	if (q_tail != q_head || fake.active)
		return 1;
	if (!present || off)
		return UINT32_MAX;
	uint32_t now = time_ms();
	if (starting)
		return loading ? 1 : ms_left(start_t, POWER_ON_MS, now);
	if (restart_due)
		return ms_left(restart_t, restart_gap, now);
	return attention ? 1 : UINT32_MAX;
}

static void mms_inject(int x0, int y0, int x1, int y1, uint32_t ms)
{
	stroke_start(&fake, x0, y0, x1, y1, ms);
}

static void mms_stats(uint32_t *att, uint32_t *err)
{
	*att = attentions;
	*err = errors + dropped;
}

static bool mms_init(void)
{
	gpio_config(GPIO_IRQ, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	int ret = i2c_init(BUS, board->touch_pins.i2c.sda, board->touch_pins.i2c.scl,
			   board->touch_pins.i2c.func, BUS_HZ);
	if (ret) {
		log_printf("touch: i2c%u refused (%d)\n", BUS, ret);
		return false;
	}
	power_off();
	power_on();
	uint8_t fw[3] = { 0 }, rev[4] = { 0 };
	ret = -1;
	for (unsigned i = 0; ret && i < PROBE_TRIES; i++) {
		wait_ms(PROBE_MS);
		ret = rd(MMS128S_REG_FW, fw, sizeof fw);
	}
	if (ret || (fw[0] == 0xff && fw[1] == 0xff && fw[2] == 0xff)) {
		log_printf("touch: no MMS128S (%d, firmware %02x %02x %02x), irq gpio %u\n", ret,
			   fw[0], fw[1], fw[2], gpio_get(GPIO_IRQ));
		power(false);
		return false;
	}
	rd(MMS128S_REG_REVISION, rev, sizeof rev);
	log_printf("touch: MMS128S boot %02x core %02x config %02x, panel %02x hw %02x group %02x "
		   "fw %02x, irq gpio %u\n",
		   fw[0], fw[1], fw[2], rev[0], rev[1], rev[2], rev[3], gpio_get(GPIO_IRQ));
	mms128s_follow_reset(&follow);
	gpio_irq_config(GPIO_IRQ, GPIO_IRQ_EDGE_FALLING, line_low);
	present = true;
	begin_start();
	return true;
}

const struct touch_driver touch_mms128s = {
	.init = mms_init,
	.poll = mms_poll,
	.stats = mms_stats,
	.inject = mms_inject,
	.asleep = mms_asleep,
	.next_ms = mms_next_ms,
};
