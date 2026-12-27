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
 * looked at. An F11 sensor with the wake gesture reports only that while
 * the screen is off, which counts as a tap where the finger last was. */
#include <string.h>
#include "asteroid.h"
#include "display/display.h"
#include "stroke.h"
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

/* F01 control 0 and F11 control 0. */
#define SLEEP_MODE   0x07
#define SENSOR_SLEEP 0x01
#define NO_SLEEP     0x04
#define CONFIGURED   0x80
#define REPORT_MODE  0x07
#define WAKE_GESTURE 0x04

/* F01 data 0, the device status. */
#define STATUS_CODE    0x0f
#define DEVICE_FAILURE 0x03
#define FLASH_PROG     0x40
#define UNCONFIGURED   0x80

#define FAILS_MAX          3
#define RECOVER_GAP_MS     1000
#define RECOVER_GAP_MAX_MS 64000

struct fn {
	uint8_t query, cmd, ctrl, data, intr, number;
};
static struct fn f01, f11, f12;
static bool present, was_down, palm_down;
static int last_x, last_y;
static unsigned status_bytes = 1, max_x = 4095, max_y = 4095;

/* Power: the board's LDO and I/O LDO, then a reset pulse. Where a
 * Qualcomm board names none, the analog supply is PM8226 LDO19 and the
 * I2C pull-ups are on LVS1, both enabled through the RPM. */
#define REG_L19      0x015200
#define REG_LVS1     0x018000
#define REG_STATUS1  0x08
#define REG_VOLTAGE1 0x40
#define REG_VOLTAGE2 0x41
#define REG_EN_CTL   0x46

static void pulse_reset(void)
{
	unsigned low = board->touch_pins.reset_active_ms, after = board->touch_pins.reset_delay_ms;
	gpio_set(GPIO_RESET, 0);
	delay_ms_fed(low ? low : RESET_LOW_MS);
	gpio_set(GPIO_RESET, 1);
	delay_ms_fed(after ? after : RESET_DONE_MS);
}

static void power_on(void)
{
	if (board->touch_pins.ldo)
		regulator_enable(board->touch_pins.ldo, board->touch_pins.ldo_uv);
#ifdef RPM_LDOA
	else
		rpm_regulator_enable(RPM_LDOA, 19);
#endif
	if (board->touch_pins.ldo_io)
		regulator_enable(board->touch_pins.ldo_io, board->touch_pins.ldo_io_uv);
#ifdef RPM_LDOA
	else
		rpm_regulator_enable(RPM_VSA, 1);
#endif
	delay_ms_fed(board->touch_pins.power_delay_ms);
	gpio_set(GPIO_RESET, 0);
	gpio_config(GPIO_RESET, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	pulse_reset();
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
#define QUEUE_LEN          16
#define WAKE_PALM_BLOCK_MS 200u
static struct touch queue[QUEUE_LEN];
static volatile unsigned q_head, q_tail;
static uint8_t irq_status[2], report[16], data_reg, data_len;
static uint32_t attentions, errors;
static uint8_t status_reg, palm_reg, palm_data, wake_reg, f11_irq_mask;
/* Asleep: the wake gesture is on, or the attention line stays masked. A
 * round is under way from the attention to its rearm. */
static volatile bool gesture, muted, round_busy;
static bool wake_sent, block_until_lift;
static uint32_t wake_palm_until;
static uint8_t no_sleep;
/* Recovery waits for the main loop: a reset pulse first when the
 * controller failed or stopped answering. */
static volatile unsigned fails;
static volatile bool recover_due, recover_reset, asleep;
static const char *volatile fault;
static volatile uint32_t recover_gap;
static uint32_t recover_t, recovers;

static void attention(unsigned pin);

static void push(const struct touch *t)
{
	unsigned next = (q_head + 1) % QUEUE_LEN;
	if (next == q_tail)
		return;
	queue[q_head] = *t;
	queue[q_head].time_ms = time_ms();
	barrier();
	q_head = next;
}

static void rearm(bool retry_edge)
{
	round_busy = false;
	/* On edge-only GPIO controllers, clearing ISR here erases any falling
	 * edge that arrived while the I2C read was in flight. */
	if (!board->touch_pins.irq_edge)
		gpio_irq_ack(GPIO_ATTN);
	if (!muted && !recover_due) {
		gpio_irq_enable(GPIO_ATTN);
		if (retry_edge && board->touch_pins.irq_edge && !gpio_get(GPIO_ATTN))
			attention(GPIO_ATTN);
	}
}

static void fail(const char *why, bool reset, bool now)
{
	fault = why;
	recover_reset |= reset;
	if (++fails >= FAILS_MAX || now)
		recover_due = true;
}

static void palm_done(int err, void *ctx)
{
	bool blocked = wake_palm_until && (int32_t)(wake_palm_until - time_ms()) > 0;
	if (!blocked)
		wake_palm_until = 0;
	bool palm = !err && !blocked && (palm_data & 2);
	if (palm && !palm_down) {
		struct touch t = { TOUCH_PALM, last_x, last_y, false, 0 };
		push(&t);
	}
	palm_down = palm;
	rearm(true);
}

static void report_done(int err, void *ctx)
{
	if (err) {
		errors++;
		fail("i2c errors", true, false);
		rearm(false);
		return;
	}
	struct touch t = { TOUCH_NONE, 0, 0, false, 0 };
	int x, y;
	bool down;
	if (gesture) {
		if (report[0] && !wake_sent) {
			struct touch d = { TOUCH_DOWN, last_x, last_y, true, 0 };
			struct touch u = { TOUCH_UP, last_x, last_y, false, 0 };
			push(&d);
			push(&u);
			wake_sent = true;
			block_until_lift = true;
			wake_palm_until = (time_ms() + WAKE_PALM_BLOCK_MS) | 1u;
		}
		rearm(true);
		return;
	}
	if (f11.number) {
		if (block_until_lift) {
			bool any = false;
			for (unsigned i = 0; i < status_bytes; i++)
				any |= report[i] != 0;
			if (any) {
				rearm(true);
				return;
			}
			block_until_lift = false;
		}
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
			rearm(true);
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
		rearm(true);
}

/* Parse F11 queries to locate large object suppression (data 28) and the
 * wake gesture register (data 38). */
static void f11_parse_offsets(unsigned *data28, unsigned *data38)
{
	*data28 = 0;
	*data38 = 0;
	uint8_t q[6], q78[2] = { 0, 0 }, q9 = 0, q12 = 0, q27 = 0;
	i2c_reg_read(BUS, ADDR, f11.query, q, 6);
	unsigned off = 6;
	bool rel = q[1] & 0x08, gestures = q[1] & 0x20;
	if (rel)
		off += 1;
	if (gestures) {
		i2c_reg_read(BUS, ADDR, f11.query + off, q78, 2);
		off += 2;
	}
	if (q[0] & 0x08) {
		i2c_reg_read(BUS, ADDR, f11.query + off, &q9, 1);
		off += 1;
	}
	if (gestures && (q78[1] & 0x04))
		off += 1;
	if (q[0] & 0x10)
		off += 1;
	if (q[0] & 0x20) {
		i2c_reg_read(BUS, ADDR, f11.query + off, &q12, 1);
		off += 1;
	}
	if (q[5] & 0x80)
		off += 1;
	if ((q[0] & 0x20) && (q12 & 0x10))
		off += 1;
	if ((q[0] & 0x20) && (q12 & 0x20))
		off += 12;
	if (q[0] & 0x40)
		i2c_reg_read(BUS, ADDR, f11.query + off, &q27, 1);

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
	if (q[5] & 0x60) {
		*data28 = d;
		d += 1;
	}
	if ((q[0] & 0x08) && (q9 & 0x40))
		d += 3;
	if ((q[0] & 0x20) && (q12 & 0x02))
		d += 1;
	if ((q[0] & 0x40) && (q27 & 0x01))
		d += 2;
	if ((q[0] & 0x20) && (q12 & 0x04))
		d += fingers;
	if (q[5] & 0x20)
		d += 1;
	if ((q[0] & 0x40) && (q27 & 0x40))
		d += 1;
	if ((q[0] & 0x40) && (q27 & 0x10))
		*data38 = d;
}

static int update(uint8_t reg, uint8_t mask, uint8_t val)
{
	uint8_t v;
	int ret = i2c_reg_read(BUS, ADDR, reg, &v, 1);
	return ret ? ret : i2c_reg_write(BUS, ADDR, reg, (uint8_t)((v & ~mask) | val));
}

/* The size above which an object counts as a palm, in control 58. */
static int set_palm_size(void)
{
	uint8_t reg = board->touch_pins.f11_ctrl58, size = board->touch_pins.f11_palm_size, v;
	if (!size)
		size = PALM_SIZE;
	if (!reg)
		return i2c_reg_write(BUS, ADDR, F11_CTRL58, size | 0x80);
	int ret = i2c_reg_read(BUS, ADDR, reg, &v, 1);
	return ret ? ret : i2c_reg_write(BUS, ADDR, reg, (uint8_t)((v & ~0x7f) | size));
}

static void status_done(int err, void *ctx)
{
	if (err) {
		errors++;
		fail("i2c errors", true, false);
		rearm(false);
		return;
	}
	uint8_t st = irq_status[0];
	if ((st & STATUS_CODE) == DEVICE_FAILURE) {
		fail("a device failure", true, true);
		rearm(false);
		return;
	}
	if ((st & UNCONFIGURED) && !(st & FLASH_PROG)) {
		fail("a reset of its own", false, true);
		rearm(false);
		return;
	}
	fails = 0;
	recover_gap = 0;
	if (gesture) {
		if (!wake_reg || !(irq_status[1] & f11_irq_mask)) {
			rearm(true);
			return;
		}
		if (i2c_start(BUS, ADDR, &wake_reg, 1, report, 1, report_done, NULL)) {
			errors++;
			fail("i2c errors", true, false);
			rearm(false);
		}
		return;
	}
	if (i2c_start(BUS, ADDR, &data_reg, 1, report, data_len, report_done, NULL)) {
		errors++;
		fail("i2c errors", true, false);
		rearm(false);
	}
}

static void attention(unsigned pin)
{
	gpio_irq_disable(GPIO_ATTN);
	if (round_busy)
		return;
	round_busy = true;
	attentions++;
	if (i2c_start(BUS, ADDR, &status_reg, 1, irq_status, 2, status_done, NULL)) {
		errors++;
		fail("i2c errors", true, false);
		rearm(false);
	}
}

static struct stroke fake;

static void rmi4_inject(int x0, int y0, int x1, int y1, uint32_t ms)
{
	stroke_start(&fake, x0, y0, x1, y1, ms);
}

static void fake_poll(void)
{
	struct touch t;
	if (!stroke_next(&fake, time_ms(), &t))
		return;
	irq_disable();
	push(&t);
	irq_enable();
}

/* An edge interrupt is waiting for a line that is low already. */
static bool stalled(void)
{
	return board->touch_pins.irq_edge && present && !muted && !recover_due && !round_busy &&
	       !i2c_busy(BUS) && !gpio_get(GPIO_ATTN);
}

/* What a reset of the controller undoes. */
static int configure(void)
{
	int ret = i2c_reg_write(BUS, ADDR, PAGE_SELECT, 0);
	if (!ret && palm_reg)
		ret = set_palm_size();
	if (!ret)
		ret = update(f01.ctrl, CONFIGURED, CONFIGURED);
	if (!ret && gesture)
		ret = update(f11.ctrl, REPORT_MODE, WAKE_GESTURE);
	return ret;
}

static void recover_poll(void)
{
	if (!recover_due || muted || asleep || time_ms() - recover_t < recover_gap)
		return;
	uint32_t flags = irq_save();
	if (round_busy) {
		irq_restore(flags);
		return;
	}
	gpio_irq_disable(GPIO_ATTN);
	irq_restore(flags);
	bool reset = recover_reset;
	log_printf("touch: %s %lu after %s (%u in a row, errors %lu)\n",
		   reset ? "reset" : "reconfigure", recovers + 1, fault, fails, errors);
	if (reset)
		pulse_reset();
	recovers++;
	recover_t = time_ms();
	recover_gap = !recover_gap                         ? RECOVER_GAP_MS :
		      recover_gap * 2 > RECOVER_GAP_MAX_MS ? RECOVER_GAP_MAX_MS :
							     recover_gap * 2;
	int ret = configure();
	if (ret) {
		log_printf("touch: configure after reset failed (%d)\n", ret);
		fail("a failed configure", true, true);
		return;
	}
	flags = irq_save();
	if (was_down) {
		struct touch u = { TOUCH_UP, last_x, last_y, false, 0 };
		push(&u);
	}
	was_down = palm_down = false;
	fails = 0;
	recover_due = recover_reset = false;
	rearm(true);
	irq_restore(flags);
}

static bool rmi4_poll(struct touch *t)
{
	i2c_poll(BUS);
	recover_poll();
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
	if (recover_due)
		return round_busy      ? 1 :
		       muted || asleep ? UINT32_MAX :
					 ms_left(recover_t, recover_gap, time_ms());
	return stalled() ? 1 : UINT32_MAX;
}

static void rmi4_asleep(bool on, bool wakes)
{
	if (!present)
		return;
	bool off = on && !wakes;
	asleep = off;
	if (!board->touch_pins.f11_wake_gesture || !f11.number)
		return;
	bool next_gesture = on && wakes;
	uint32_t flags = irq_save();
	muted = true;
	gpio_irq_disable(GPIO_ATTN);
	irq_restore(flags);

	/* Drain any in-flight continuous-mode round before changing F11 mode. */
	uint32_t t0 = time_ms();
	while (round_busy && time_ms() - t0 < 50)
		i2c_poll(BUS);

	int mode = update(f11.ctrl, REPORT_MODE, next_gesture ? WAKE_GESTURE : 0);
	int power = update(f01.ctrl, SLEEP_MODE, off ? SENSOR_SLEEP : no_sleep);
	if (mode || power)
		log_printf("touch: sleep mode not set (%d, %d)\n", mode, power);

	bool clear_block = on;
	if (!on && block_until_lift) {
		uint8_t st[4] = { 0 };
		if (status_bytes <= sizeof st &&
		    !i2c_reg_read(BUS, ADDR, data_reg, st, status_bytes)) {
			bool any = false;
			for (unsigned i = 0; i < status_bytes; i++)
				any |= st[i] != 0;
			if (!any)
				clear_block = true;
		} else {
			clear_block = true;
		}
	}

	flags = irq_save();
	gesture = next_gesture;
	muted = off;
	wake_sent = false;
	was_down = palm_down = false;
	if (clear_block)
		block_until_lift = false;
	if (on)
		wake_palm_until = 0;
	if (!muted && !round_busy)
		rearm(true);
	irq_restore(flags);
	wake_pin_touch(!off);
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
		ret = i2c_reg_read(BUS, ADDR, PAGE_SELECT, e, 1);
	if (ret) {
		log_printf("touch: no answer on i2c (%d)\n", ret);
		return false;
	}

	i2c_reg_write(BUS, ADDR, PAGE_SELECT, 0);
	unsigned intr_count = 0;
	for (uint8_t a = PDT_START; a > 0x20; a -= 6) {
		if (i2c_reg_read(BUS, ADDR, a, e, 6))
			return false;
		struct fn f = { e[0], e[1], e[2], e[3], e[4] & 7, e[5] };
		if (!f.number || f.number == 0xff)
			break;
		log_printf("touch: F%02x query %02x cmd %02x ctrl %02x data %02x irqs %u\n",
			   f.number, f.query, f.cmd, f.ctrl, f.data, f.intr);
		if (f.number == 0x01)
			f01 = f;
		else if (f.number == 0x11) {
			f11 = f;
			f11_irq_mask = (uint8_t)(((1u << f.intr) - 1u) << intr_count);
		} else if (f.number == 0x12)
			f12 = f;
		intr_count += f.intr;
	}
	if (!f01.number || (!f11.number && !f12.number)) {
		log_printf("touch: F01 or 2D sensor not found\n");
		return false;
	}
	uint8_t id[11] = { 0 };
	i2c_reg_read(BUS, ADDR, f01.query + 11, id, 10);
	uint8_t st[2];
	i2c_reg_read(BUS, ADDR, f01.data, st, 2);
	if (f11.number) {
		uint8_t q[2], c[4];
		i2c_reg_read(BUS, ADDR, f11.query, q, 2);
		unsigned fingers = (q[1] & 7) <= 4 ? (q[1] & 7) + 1 : 10;
		status_bytes = (fingers + 3) / 4;
		i2c_reg_read(BUS, ADDR, f11.ctrl + 6, c, 4);
		max_x = c[0] | (c[1] & 0xf) << 8;
		max_y = c[2] | (c[3] & 0xf) << 8;
		log_printf("touch: F11 %u fingers, %u status bytes, max %u x %u\n", fingers,
			   status_bytes, max_x, max_y);
	}
	if (f11.number) {
		unsigned d28 = 0, d38 = 0;
		f11_parse_offsets(&d28, &d38);
		if (d28 && !set_palm_size())
			palm_reg = (uint8_t)(f11.data + d28);
		if (d38)
			wake_reg = (uint8_t)(f11.data + d38);
		log_printf("touch: palm detection %s (+%u), wake gesture %s (+%u)\n",
			   palm_reg ? "on" : "off", d28, wake_reg ? "on" : "off", d38);
	}
	log_printf("touch: product %s, status %02x irq %02x, attn %u\n", (char *)id, st[0], st[1],
		   gpio_get(GPIO_ATTN));
	uint8_t ctrl;
	if (!i2c_reg_read(BUS, ADDR, f01.ctrl, &ctrl, 1)) {
		no_sleep = ctrl & NO_SLEEP;
		if (i2c_reg_write(BUS, ADDR, f01.ctrl, ctrl | CONFIGURED))
			log_printf("touch: configured bit not set\n");
	}
	status_reg = f01.data;
	data_reg = f11.number ? f11.data : f12.data;
	data_len = f11.number ? (uint8_t)(status_bytes + 5) : 8 * F12_OBJECTS;
	gpio_irq_config(GPIO_ATTN,
			board->touch_pins.irq_edge ? GPIO_IRQ_EDGE_FALLING : GPIO_IRQ_LEVEL_LOW,
			attention);
	gpio_irq_enable(GPIO_ATTN);
	present = true;
	return true;
}

const struct touch_driver touch_rmi4 = {
	.init = rmi4_init,
	.poll = rmi4_poll,
	.stats = rmi4_stats,
	.inject = rmi4_inject,
	.asleep = rmi4_asleep,
	.next_ms = rmi4_next_ms,
};
