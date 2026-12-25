/* On ray its 1.8 V supply also feeds the crown's I/O, so it stays on. */
#include <string.h>
#include "asteroid.h"
#include "display/display.h"
#include "input/raydium.h"
#include "input/touch.h"

#define BUS        (board->touch_pins.i2c.bus)
#define ADDR       (board->touch_pins.i2c.addr)
#define GPIO_IRQ   (board->touch_pins.irq)
#define GPIO_RESET (board->touch_pins.reset)
#define BUS_HZ     100000
#define RANGE      (board->touch_pins.range)
#define SPAN_W     (board->touch_pins.grid_w ? board->touch_pins.grid_w : RANGE)
#define SPAN_H     (board->touch_pins.grid_h ? board->touch_pins.grid_h : RANGE)

#define RESET_LOW_MS 5
#define BOOT_MS      360
#define RESUME_MS    100
#define SLEEP_MS     750
#define LIFT_MS      200
#define STALL_MS     50

enum mode {
	ACTIVE,
	GESTURE,
	SLEEP
};

#define QUEUE_LEN 16
static struct touch queue[QUEUE_LEN];
static volatile unsigned q_head, q_tail;
static volatile bool round_busy, was_down, palm_down, holding, wake_tap;
static volatile uint32_t round_t, report_t;
static const uint8_t page0[RAYDIUM_PAGE_LEN] = { RAYDIUM_REG_PAGE, RAYDIUM_PAGE_0 };
static const uint8_t ack[2] = { RAYDIUM_REG_STATUS, 0 };
static const uint8_t palm_reg = RAYDIUM_REG_PALM_STATUS, status_reg = RAYDIUM_REG_STATUS,
		     points_reg = RAYDIUM_REG_POINTS;
static uint8_t palm, status[RAYDIUM_STATUS_LEN], points[RAYDIUM_POINTS_LEN];
static uint32_t attentions, errors, dropped, stalls;
static bool present;
static struct raydium_wake wake;
static volatile enum mode mode;
static enum mode want;

static enum {
	RESUME_DONE,
	RESUME_RESET,
	RESUME_BOOT
} resume_step;

static uint32_t resume_t;
static bool core_stop;
static uint32_t sleep_t;
static int cur_id, last_x, last_y;

static int wr(const uint8_t *buf, unsigned n)
{
	return i2c_xfer(BUS, ADDR, buf, n, NULL, 0);
}

static int rd(uint8_t reg, uint8_t *buf, unsigned n)
{
	return i2c_xfer(BUS, ADDR, &reg, 1, buf, n);
}

static void wait_ms(uint32_t ms)
{
	for (; ms; ms -= ms < 10 ? ms : 10) {
		delay_ms(ms < 10 ? ms : 10);
		wdt_feed();
	}
}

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

static void tap(int x, int y)
{
	struct touch t = { TOUCH_DOWN, x, y, true, 0 };
	push(&t);
	t.event = TOUCH_UP;
	t.down = false;
	push(&t);
}

static void rearm(void)
{
	if (wake_tap) {
		wake_tap = false;
		tap(last_x, last_y);
	}
	round_busy = false;
	round_t = time_ms();
	if (!holding && mode != SLEEP)
		gpio_irq_enable(GPIO_IRQ, true);
}

static void gesture_report(const struct raydium_report *r)
{
	if (!r->bad && r->count) {
		last_x = raydium_scale(r->points[0].x, SPAN_W, fb.width);
		last_y = raydium_scale(r->points[0].y, SPAN_H, fb.height);
	}
}

static void active_report(const struct raydium_report *r)
{
	if (r->bad) {
		dropped++;
		return;
	}
	if (!r->fresh && !r->palm && !palm_down)
		return;
	report_t = time_ms();
	const struct raydium_point *f = raydium_follow(r, was_down ? cur_id : -1);
	struct touch t = { TOUCH_NONE, last_x, last_y, false, 0 };
	if (r->palm && !palm_down) {
		if (was_down) {
			t.event = TOUCH_UP;
			push(&t);
			was_down = false;
		}
		t.event = TOUCH_PALM;
		push(&t);
		palm_down = true;
	} else if (palm_down) {
		if (!r->palm && !f)
			palm_down = false;
	} else if (f) {
		t.x = last_x = raydium_scale(f->x, SPAN_W, fb.width);
		t.y = last_y = raydium_scale(f->y, SPAN_H, fb.height);
		t.event = was_down ? TOUCH_MOVE : TOUCH_DOWN;
		t.down = true;
		cur_id = f->id;
		was_down = true;
		push(&t);
	} else if (was_down) {
		t.event = TOUCH_UP;
		was_down = false;
		push(&t);
	}
}

static void report(void)
{
	struct raydium_report r;
	raydium_parse(status, points, palm, &r);
	if (mode == GESTURE)
		gesture_report(&r);
	else
		active_report(&r);
	rearm();
}

static void ack_done(int err, void *ctx)
{
	if (err)
		errors++;
	report();
}

static void points_done(int err, void *ctx)
{
	if (err) {
		errors++;
		status[0] = 0;
	}
	if (!status[0])
		report();
	else if (i2c_start(BUS, ADDR, ack, sizeof ack, NULL, 0, ack_done, NULL))
		ack_done(-1, NULL);
}

static void status_done(int err, void *ctx)
{
	unsigned len = err ? 0 : raydium_points_len(status);
	if (err) {
		errors++;
		memset(status, 0, sizeof status);
	}
	if (!status[0] || !len)
		points_done(0, NULL);
	else if (i2c_start(BUS, ADDR, &points_reg, 1, points, len, points_done, NULL))
		points_done(-1, NULL);
}

static void palm_done(int err, void *ctx)
{
	if (err) {
		errors++;
		palm = 0;
	}
	if (i2c_start(BUS, ADDR, &status_reg, 1, status, sizeof status, status_done, NULL))
		status_done(-1, NULL);
}

/* Selecting page 0 lets the interrupt line go. */
static void page_done(int err, void *ctx)
{
	if (err) {
		errors++;
		rearm();
	} else if (i2c_start(BUS, ADDR, &palm_reg, 1, &palm, 1, palm_done, NULL)) {
		palm_done(-1, NULL);
	}
}

/* Called with interrupts masked. */
static void start_round(void)
{
	gpio_irq_enable(GPIO_IRQ, false);
	gpio_irq_ack(GPIO_IRQ);
	round_busy = true;
	round_t = time_ms();
	attentions++;
	if (mode == GESTURE && raydium_wake_irq(&wake, round_t))
		wake_tap = true;
	if (i2c_start(BUS, ADDR, page0, sizeof page0, NULL, 0, page_done, NULL)) {
		errors++;
		rearm();
	}
}

static void attention(unsigned pin)
{
	if (!round_busy && !holding)
		start_round();
}

/* A missed edge with the line still low would stop reports for good. */
static void stall_poll(void)
{
	if (!present || round_busy || holding || mode == SLEEP || gpio_get(GPIO_IRQ) ||
	    time_ms() - round_t < STALL_MS)
		return;
	uint32_t flags = irq_save();
	if (!round_busy) {
		start_round();
		stalls++;
	}
	irq_restore(flags);
}

static void release(void)
{
	uint32_t flags = irq_save();
	if (was_down) {
		struct touch t = { TOUCH_UP, last_x, last_y, false, 0 };
		push(&t);
		was_down = false;
	}
	palm_down = false;
	irq_restore(flags);
}

static void end_change(enum mode to)
{
	uint32_t flags = irq_save();
	struct raydium_wake was = wake;
	bool left_gesture = mode == GESTURE && to != GESTURE;
	if (to == GESTURE && mode != GESTURE)
		wake = (struct raydium_wake){ 0 };
	mode = to;
	holding = false;
	wake_pin_touch(mode != SLEEP);
	if (mode != SLEEP && !round_busy) {
		round_t = time_ms();
		gpio_irq_enable(GPIO_IRQ, true);
	}
	irq_restore(flags);
	if (left_gesture)
		log_printf("touch: tap to wake, %u interrupts, %u taps\n", (unsigned)was.interrupts,
			   (unsigned)was.taps);
	log_printf("touch: %s\n", mode == ACTIVE  ? "active" :
				  mode == GESTURE ? "tap to wake" :
						    "asleep");
}

static void stop_core(void)
{
	uint8_t addr[RAYDIUM_PDA_ADDR_LEN], word[5] = { (uint8_t)RAYDIUM_CORE_ADDR };
	raydium_pda_addr(RAYDIUM_CORE_ADDR,
			 RAYDIUM_PDA_ENABLE | RAYDIUM_PDA2_DISABLE | RAYDIUM_PDA_WORD, addr);
	int ret = i2c_xfer(BUS, RAYDIUM_I2C_EID, addr, sizeof addr, NULL, 0);
	if (!ret) {
		delay_us(80);
		ret = wr(word, sizeof word);
	}
	if (ret)
		errors++;
	log_printf("touch: core %s\n", ret ? "stop failed" : "stopped");
}

static void change_poll(void)
{
	uint32_t now = time_ms();
	if (resume_step == RESUME_RESET && now - resume_t >= RESET_LOW_MS) {
		gpio_set(GPIO_RESET, 1);
		resume_step = RESUME_BOOT;
		resume_t = now;
	} else if (resume_step == RESUME_BOOT && now - resume_t >= RESUME_MS) {
		resume_step = RESUME_DONE;
		if (wr(page0, sizeof page0))
			errors++;
		end_change(want == SLEEP ? ACTIVE : want);
	}
	if (core_stop && mode == SLEEP && want == SLEEP && now - sleep_t >= SLEEP_MS) {
		core_stop = false;
		stop_core();
	}
	if (resume_step != RESUME_DONE || mode == want)
		return;
	uint32_t flags = irq_save();
	holding = true;
	gpio_irq_enable(GPIO_IRQ, false);
	bool busy = round_busy;
	irq_restore(flags);
	if (busy)
		return;
	if (mode == SLEEP) {
		core_stop = false;
		gpio_set(GPIO_RESET, 0);
		resume_step = RESUME_RESET;
		resume_t = now;
		return;
	}
	if (want == SLEEP) {
		const uint8_t cmd[2] = { RAYDIUM_REG_HOST_CMD, RAYDIUM_HOST_CMD_PWR_SLEEP };
		core_stop = !wr(page0, sizeof page0) && !wr(cmd, sizeof cmd);
		if (!core_stop)
			errors++;
		sleep_t = now;
	}
	end_change(want);
}

static void raydium_asleep(bool on, bool wakes)
{
	if (!present)
		return;
	if (on)
		release();
	want = !on ? ACTIVE : wakes ? GESTURE : SLEEP;
}

static uint32_t raydium_next_ms(void)
{
	if (!present)
		return UINT32_MAX;
	uint32_t now = time_ms();
	if (resume_step != RESUME_DONE)
		return ms_left(resume_t, resume_step == RESUME_RESET ? RESET_LOW_MS : RESUME_MS,
			       now);
	if (mode != want)
		return round_busy ? 1 : 0;
	if (core_stop)
		return ms_left(sleep_t, SLEEP_MS, now);
	return was_down || palm_down ? ms_left(report_t, LIFT_MS, now) : UINT32_MAX;
}

static struct {
	bool active, down;
	int x0, y0, x1, y1;
	uint32_t start_ms, duration_ms, last;
} fake;

static void raydium_inject(int x0, int y0, int x1, int y1, uint32_t ms)
{
	fake.x0 = x0;
	fake.y0 = y0;
	fake.x1 = x1;
	fake.y1 = y1;
	fake.duration_ms = ms ? ms : 1;
	fake.down = false;
	fake.active = true;
}

static void fake_poll(void)
{
	uint32_t now = time_ms();
	struct touch t = { TOUCH_DOWN, fake.x0, fake.y0, true, 0 };
	if (!fake.down) {
		fake.down = true;
		fake.start_ms = fake.last = now;
	} else if (now - fake.start_ms >= fake.duration_ms) {
		t = (struct touch){ TOUCH_UP, fake.x1, fake.y1, false, 0 };
		fake.active = false;
	} else if (now - fake.last >= 16) {
		int32_t f = (int32_t)((now - fake.start_ms) * 1024 / fake.duration_ms);
		t = (struct touch){ TOUCH_MOVE, fake.x0 + (fake.x1 - fake.x0) * f / 1024,
				    fake.y0 + (fake.y1 - fake.y0) * f / 1024, true, 0 };
		fake.last = now;
	} else {
		return;
	}
	uint32_t flags = irq_save();
	push(&t);
	irq_restore(flags);
}

static bool raydium_poll(struct touch *t)
{
	i2c_poll(BUS);
	if (present)
		change_poll();
	stall_poll();
	if (present && mode == ACTIVE && (was_down || palm_down) && !round_busy &&
	    time_ms() - report_t >= LIFT_MS)
		release();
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

static void raydium_stats(uint32_t *att, uint32_t *err)
{
	*att = attentions;
	*err = errors + dropped + stalls;
}

static void power_on(void)
{
	gpio_set(GPIO_RESET, 1);
	gpio_config(GPIO_RESET, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	if (board->touch_pins.ldo && regulator_on(board->touch_pins.ldo, board->touch_pins.ldo_uv))
		log_printf("touch: ldo %u on not acknowledged\n", board->touch_pins.ldo);
	delay_ms(1);
	gpio_set(GPIO_RESET, 0);
	delay_ms(RESET_LOW_MS);
	gpio_set(GPIO_RESET, 1);
	wait_ms(BOOT_MS);
}

/* The vendor's check: only a running chip in PDA2 mode answers. */
static int check_chip(uint8_t *word)
{
	uint8_t cfg[RAYDIUM_PDA_CFG_LEN], page[RAYDIUM_PAGE_LEN];
	raydium_pda_cfg(RAYDIUM_CHECK_I2C_ADDR, RAYDIUM_PDA_ENABLE, cfg);
	raydium_page(RAYDIUM_PAGE_PDA, page);
	int ret = wr(page0, sizeof page0);
	if (!ret)
		ret = wr(cfg, sizeof cfg);
	if (!ret)
		ret = wr(page, sizeof page);
	if (!ret)
		ret = rd((uint8_t)RAYDIUM_CHECK_I2C_ADDR, word, 4);
	if (!ret)
		ret = wr(page0, sizeof page0);
	return ret;
}

static bool raydium_init(void)
{
	gpio_config(GPIO_IRQ, 0, GPIO_INPUT, GPIO_PULL_UP, 2);
	power_on();
	uint8_t word[4] = { 0 };
	int ret = i2c_init(BUS, board->touch_pins.i2c.sda, board->touch_pins.i2c.scl,
			   board->touch_pins.i2c.func, BUS_HZ);
	if (!ret)
		ret = check_chip(word);
	if (ret) {
		log_printf("touch: no Raydium (%d), irq gpio %u\n", ret, gpio_get(GPIO_IRQ));
		return false;
	}
	uint8_t fw[4] = { 0 }, panel[8] = { 0 };
	rd(RAYDIUM_REG_FW_VERSION, fw, sizeof fw);
	rd(RAYDIUM_REG_PANEL, panel, sizeof panel);
	log_printf("touch: Raydium firmware %08x, panel %02x%02x%02x%02x%02x%02x, check %02x%02x, "
		   "irq gpio %u\n",
		   (unsigned)raydium_fw_version(fw), panel[0], panel[1], panel[2], panel[3],
		   panel[4], panel[5], word[3], word[2], gpio_get(GPIO_IRQ));

	gpio_irq_config(GPIO_IRQ, GPIO_IRQ_EDGE_FALLING, attention);
	round_t = report_t = time_ms();
	mode = want = ACTIVE;
	present = true;
	gpio_irq_enable(GPIO_IRQ, true);
	return true;
}

const struct touch_driver touch_raydium = {
	.init = raydium_init,
	.poll = raydium_poll,
	.stats = raydium_stats,
	.inject = raydium_inject,
	.asleep = raydium_asleep,
	.next_ms = raydium_next_ms,
};
