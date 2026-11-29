/* Synaptics RMI4 touch controller on the board's I2C bus.
 * The function table on
 * page 0 starts at 0xE9 and grows downwards, six bytes per entry (query,
 * command, control and data base, interrupt count, function number); it
 * is scanned for F01 (device control: status, interrupt status) and the
 * 2D sensor, F11 (finger state byte then 5 bytes per finger: x and y high
 * bytes, low nibbles, width, pressure) or F12 (8 bytes per object: type,
 * x, y, z, wx, wy). The attention line is low while a report is
 * pending and raises a pin interrupt, on its level or on its falling
 * edge. An F12 sensor reports a palm as its own object type, or as an
 * object wider than the board's threshold; the first two objects are
 * looked at. */
#include <string.h>
#include "asteroid.h"
#include "display/display.h"
#include "touch.h"

#define BUS           (board->touch_pins.i2c.bus)
#define F11_CTRL58    0x64
#define PALM_SIZE     40
#define F12_PALM      0x03
#define F12_OBJECTS   2
#define RESET_LOW_MS  160
#define RESET_DONE_MS 150
#define ADDR          (board->touch_pins.i2c.addr)
#define PDT_START     0xe9
#define PAGE_SELECT   0xff
#define GPIO_ATTN     (board->touch_pins.irq)
#define GPIO_RESET    (board->touch_pins.reset)

struct fn {
	uint8_t query, cmd, ctrl, data, intr, number;
};
static struct fn f01, f11, f12;
static bool present, was_down, palm_down;
static int last_x, last_y;
static unsigned status_bytes = 1, max_x = 4095, max_y = 4095;

static int rd(uint8_t reg, uint8_t *buf, unsigned n)
{
	return i2c_xfer(BUS, ADDR, &reg, 1, buf, n);
}

static int wr(uint8_t reg, uint8_t val)
{
	uint8_t buf[2] = { reg, val };
	return i2c_xfer(BUS, ADDR, buf, 2, NULL, 0);
}

/* Power: the board's LDO and I/O LDO, then a reset pulse. Where a
 * Qualcomm board names none, the analog supply is PM8226 LDO19 and the
 * I2C pull-ups are on LVS1, both enabled through the RPM. */
#define REG_L19      0x015200
#define REG_LVS1     0x018000
#define REG_STATUS1  0x08
#define REG_VOLTAGE1 0x40
#define REG_VOLTAGE2 0x41
#define REG_EN_CTL   0x46

static void wait_ms(unsigned ms)
{
	while (ms) {
		unsigned step = ms < 10 ? ms : 10;
		delay_ms(step);
		wdt_feed();
		ms -= step;
	}
}

static void power_on(void)
{
	if (board->touch_pins.ldo)
		regulator_on(board->touch_pins.ldo, board->touch_pins.ldo_uv);
#ifdef RPM_LDOA
	else
		rpm_regulator_enable(RPM_LDOA, 19, true);
#endif
	if (board->touch_pins.ldo_io)
		regulator_on(board->touch_pins.ldo_io, board->touch_pins.ldo_io_uv);
#ifdef RPM_LDOA
	else
		rpm_regulator_enable(RPM_VSA, 1, true);
#endif
	wait_ms(board->touch_pins.power_delay_ms);
	unsigned low = board->touch_pins.reset_active_ms, after = board->touch_pins.reset_delay_ms;
	gpio_set(GPIO_RESET, 0);
	gpio_config(GPIO_RESET, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	wait_ms(low ? low : RESET_LOW_MS);
	gpio_set(GPIO_RESET, 1);
	wait_ms(after ? after : RESET_DONE_MS);
#ifdef RPM_LDOA
	log_printf(
		"touch: sid1 rev %02x, l19 status %02x volt %02x.%02x, lvs1 status %02x, reset gpio %u\n",
		pmic_read(0x010104), pmic_read(REG_L19 + REG_STATUS1),
		pmic_read(REG_L19 + REG_VOLTAGE1), pmic_read(REG_L19 + REG_VOLTAGE2),
		pmic_read(REG_LVS1 + REG_STATUS1), gpio_get(GPIO_RESET));
#else
	log_printf("touch: reset gpio %u\n", gpio_get(GPIO_RESET));
#endif
}

/* Attention handling, all in interrupt context: the pin interrupt is
 * masked, the interrupt status of F01 is read (which releases the line),
 * then the finger data; the decoded event is queued
 * and the pin interrupt unmasked again, so a line still held low starts
 * the next round at once. With an edge interrupt such a line raises none
 * and the poll starts the round. */
#define QUEUE_LEN 16
static struct touch queue[QUEUE_LEN];
static volatile unsigned q_head, q_tail;
static uint8_t irq_status[2], report[16], data_reg, data_len;
static uint32_t attentions, errors;
static uint8_t status_reg, palm_reg, palm_data;

static void push(const struct touch *t)
{
	unsigned next = (q_head + 1) % QUEUE_LEN;
	if (next == q_tail)
		return;
	queue[q_head] = *t;
	queue[q_head].ms = time_ms();
	barrier();
	q_head = next;
}

static void rearm(void)
{
	gpio_irq_ack(GPIO_ATTN);
	gpio_irq_enable(GPIO_ATTN, true);
}

static void palm_done(int err, void *ctx)
{
	bool palm = !err && (palm_data & 2);
	if (palm && !palm_down) {
		struct touch t = { TOUCH_PALM, last_x, last_y, false, 0 };
		push(&t);
	}
	palm_down = palm;
	rearm();
}

static void report_done(int err, void *ctx)
{
	if (err) {
		errors++;
		rearm();
		return;
	}
	struct touch t = { TOUCH_NONE, 0, 0, false, 0 };
	int x, y;
	bool down;
	if (f11.number) {
		const uint8_t *f = report + status_bytes;
		down = (report[0] & 3) != 0;
		x = (f[0] << 4 | (f[2] & 0xf)) * (int)fb.width / (int)(max_x + 1);
		y = (f[1] << 4 | f[2] >> 4) * (int)fb.height / (int)(max_y + 1);
	} else {
		bool palm = false, any = false;
		unsigned wide = board->touch_pins.palm_width;
		for (unsigned i = 0; i < F12_OBJECTS; i++) {
			const uint8_t *o = report + 8 * i;
			any |= o[0] != 0;
			palm |= o[0] == F12_PALM || (o[0] && wide && (o[6] > wide || o[7] > wide));
		}
		if (palm || palm_down) {
			if (palm && !palm_down) {
				if (was_down) {
					struct touch u = { TOUCH_UP, last_x, last_y, false, 0 };
					push(&u);
				}
				struct touch p = { TOUCH_PALM, last_x, last_y, false, 0 };
				push(&p);
				was_down = false;
			}
			palm_down = palm || any;
			rearm();
			return;
		}
		down = report[0] != 0;
		x = report[1] | report[2] << 8;
		y = report[3] | report[4] << 8;
	}
	if (down) {
		t.event = was_down ? TOUCH_MOVE : TOUCH_DOWN;
		last_x = x;
		last_y = y;
	} else if (was_down) {
		t.event = TOUCH_UP;
		x = last_x;
		y = last_y;
	}
	t.x = x;
	t.y = y;
	t.down = down;
	was_down = down;
	if (t.event != TOUCH_NONE)
		push(&t);
	if (!palm_reg || i2c_start(BUS, ADDR, &palm_reg, 1, &palm_data, 1, palm_done, NULL))
		rearm();
}

/* Large object suppression flags a palm in F11 data 28; its offset follows
 * from which F11 queries and data registers the sensor has. */
static unsigned f11_data28(void)
{
	uint8_t q[6], q78[2] = { 0, 0 }, q9 = 0;
	rd(f11.query, q, 6);
	unsigned off = 6;
	bool rel = q[1] & 0x08, gestures = q[1] & 0x20;
	if (rel)
		off += 1;
	if (gestures) {
		rd(f11.query + off, q78, 2);
		off += 2;
	}
	if (q[0] & 0x08)
		rd(f11.query + off, &q9, 1);
	if (!(q[5] & 0x60))
		return 0;
	unsigned fingers = (q[1] & 7) <= 4 ? (q[1] & 7) + 1 : 10,
		 d = (fingers + 3) / 4 + 5 * fingers;
	if (rel)
		d += 2 * fingers;
	if (gestures) {
		if (q78[0])
			d += 1;
		if (q78[0] || q78[1])
			d += 1;
		if (q78[0] & 0x50)
			d += 1;
		if ((q78[0] & 0x10) || (q78[1] & 0x02))
			d += 2;
		if (q78[1] & 0x04)
			d += (fingers + 3) / 4;
		if ((q78[1] & 0x08) || (q78[1] & 0x20) || (q78[0] & 0x80))
			d += 2;
		if ((q78[1] & 0x08) && (q78[1] & 0x10))
			d += 2;
	}
	if ((q[0] & 0x08) && (q9 & 0x20))
		d += 10 * fingers;
	return d;
}

/* The size above which an object counts as a palm, in control 58. */
static int set_palm_size(void)
{
	uint8_t reg = board->touch_pins.f11_ctrl58, size = board->touch_pins.f11_palm_size, v;
	if (!size)
		size = PALM_SIZE;
	if (!reg)
		return wr(F11_CTRL58, size | 0x80);
	int ret = rd(reg, &v, 1);
	return ret ? ret : wr(reg, (uint8_t)((v & ~0x7f) | size));
}

static void status_done(int err, void *ctx)
{
	if (err || i2c_start(BUS, ADDR, &data_reg, 1, report, data_len, report_done, NULL)) {
		errors++;
		rearm();
	}
}

static void attention(unsigned pin)
{
	gpio_irq_enable(GPIO_ATTN, false);
	attentions++;
	if (i2c_start(BUS, ADDR, &status_reg, 1, irq_status, 2, status_done, NULL)) {
		errors++;
		rearm();
	}
}

static struct {
	bool active, down;
	int x0, y0, x1, y1;
	uint32_t t0, ms, last;
} fake;

static void rmi4_inject(int x0, int y0, int x1, int y1, uint32_t ms)
{
	fake.x0 = x0;
	fake.y0 = y0;
	fake.x1 = x1;
	fake.y1 = y1;
	fake.ms = ms ? ms : 1;
	fake.down = false;
	fake.active = true;
}

static void fake_poll(void)
{
	uint32_t now = time_ms();
	struct touch t = { TOUCH_DOWN, fake.x0, fake.y0, true, 0 };
	if (!fake.down) {
		fake.down = true;
		fake.t0 = fake.last = now;
	} else if (now - fake.t0 >= fake.ms) {
		t = (struct touch){ TOUCH_UP, fake.x1, fake.y1, false, 0 };
		fake.active = false;
	} else if (now - fake.last >= 16) {
		int32_t f = (int32_t)((now - fake.t0) * 1024 / fake.ms);
		t = (struct touch){ TOUCH_MOVE, fake.x0 + (fake.x1 - fake.x0) * f / 1024,
				    fake.y0 + (fake.y1 - fake.y0) * f / 1024, true, 0 };
		fake.last = now;
	} else {
		return;
	}
	irq_disable();
	push(&t);
	irq_enable();
}

/* An edge interrupt is waiting for a line that is low already. */
static bool stalled(void)
{
	return board->touch_pins.irq_edge && present && !i2c_busy(BUS) && !gpio_get(GPIO_ATTN);
}

static bool rmi4_poll(struct touch *t)
{
	i2c_poll(BUS);
	uint32_t flags = irq_save();
	if (stalled())
		attention(GPIO_ATTN);
	irq_restore(flags);
	if (fake.active)
		fake_poll();
	if (q_tail == q_head)
		return false;
	barrier();
	*t = queue[q_tail];
	barrier();
	q_tail = (q_tail + 1) % QUEUE_LEN;
	return true;
}

static uint32_t rmi4_next_ms(void)
{
	return stalled() ? 1 : UINT32_MAX;
}

static void rmi4_stats(uint32_t *att, uint32_t *err)
{
	*att = attentions;
	*err = errors;
}

static bool rmi4_init(void)
{
	gpio_config(GPIO_ATTN, 0, GPIO_INPUT, GPIO_PULL_UP, 2);
	power_on();
	uint8_t e[6];
	int ret = i2c_init(BUS, board->touch_pins.i2c.sda, board->touch_pins.i2c.scl,
			   board->touch_pins.i2c.func, 384000);
	if (!ret)
		ret = rd(PAGE_SELECT, e, 1);
	if (ret) {
		log_printf("touch: no answer on i2c (%d)\n", ret);
		return false;
	}

	wr(PAGE_SELECT, 0);
	for (uint8_t a = PDT_START; a > 0x20; a -= 6) {
		if (rd(a, e, 6))
			return false;
		struct fn f = { e[0], e[1], e[2], e[3], e[4] & 7, e[5] };
		if (!f.number || f.number == 0xff)
			break;
		log_printf("touch: F%02x query %02x cmd %02x ctrl %02x data %02x irqs %u\n",
			   f.number, f.query, f.cmd, f.ctrl, f.data, f.intr);
		if (f.number == 0x01)
			f01 = f;
		else if (f.number == 0x11)
			f11 = f;
		else if (f.number == 0x12)
			f12 = f;
	}
	if (!f01.number || (!f11.number && !f12.number)) {
		log_printf("touch: F01 or 2D sensor not found\n");
		return false;
	}
	uint8_t id[11] = { 0 };
	rd(f01.query + 11, id, 10);
	uint8_t st[2];
	rd(f01.data, st, 2);
	if (f11.number) {
		uint8_t q[2], c[4];
		rd(f11.query, q, 2);
		unsigned fingers = (q[1] & 7) <= 4 ? (q[1] & 7) + 1 : 10;
		status_bytes = (fingers + 3) / 4;
		rd(f11.ctrl + 6, c, 4);
		max_x = c[0] | (c[1] & 0xf) << 8;
		max_y = c[2] | (c[3] & 0xf) << 8;
		log_printf("touch: F11 %u fingers, %u status bytes, max %u x %u\n", fingers,
			   status_bytes, max_x, max_y);
	}
	if (f11.number) {
		unsigned d = f11_data28();
		if (d && !set_palm_size())
			palm_reg = (uint8_t)(f11.data + d);
		log_printf("touch: palm detection %s, data 28 at +%u\n", palm_reg ? "on" : "off",
			   d);
	}
	log_printf("touch: product %s, status %02x irq %02x, attn %u\n", (char *)id, st[0], st[1],
		   gpio_get(GPIO_ATTN));
	status_reg = f01.data;
	data_reg = f11.number ? f11.data : f12.data;
	data_len = f11.number ? (uint8_t)(status_bytes + 5) : 8 * F12_OBJECTS;
	gpio_irq_config(GPIO_ATTN,
			board->touch_pins.irq_edge ? GPIO_IRQ_EDGE_FALLING : GPIO_IRQ_LEVEL_LOW,
			attention);
	gpio_irq_enable(GPIO_ATTN, true);
	present = true;
	return true;
}

const struct touch_driver touch_rmi4 = {
	.init = rmi4_init,
	.poll = rmi4_poll,
	.stats = rmi4_stats,
	.inject = rmi4_inject,
	.next_ms = rmi4_next_ms,
};
