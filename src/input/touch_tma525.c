/* Cypress TMA525B on beluga, run by either of its processors, and CS445A
 * on sawfish, in their packet protocol over I2C: a report starts with its
 * length, little-endian, and a read from the start gives the whole of it.
 * Report 1 is the touches: their count in byte 5, the records from byte 7,
 * 10 bytes each, the first finger's tip in bit 7 of its byte 1, its event
 * in bits 5-6 (none: nothing to take), and the controller's y then x in
 * bytes 2-5, or x then y where the board says so, on a grid over the
 * whole glass that the board can give as smaller than the panel. Beluga's
 * stock switches it to its easy wake mode after reset; that reports
 * touches on a coarse grid, so only its switch back before letting go of
 * the controller is done here. The line going low says a report is
 * waiting; the interrupt only marks it, and the read is done from the
 * main loop, where the bus's other users are. */
#include "asteroid.h"
#include "display/display.h"
#include "input/touch.h"
#include "input/stroke.h"
#include "input/tma525_proto.h"

#define BUS           (board->touch_pins.i2c.bus)
#define ADDR          (board->touch_pins.i2c.addr)
#define GPIO_IRQ      (board->touch_pins.irq)
#define GPIO_RESET    (board->touch_pins.reset)
#define REPORT_MAX    107
#define REPORT_TOUCH  1
#define PALM          0x20
#define TIP           0x80
#define EVENT(b)      ((b) >> 5 & 3)
#define BOOT_WAIT_MS  500
#define SYSINFO_TRIES 50

#define FAILS_MAX          3
#define RESTART_GAP_MS     1000
#define RESTART_GAP_MAX_MS 64000

static volatile bool attention;
static bool was_down, asleep, lent, up, deep;
static int last_x, last_y;
static uint32_t attentions, errors;
static unsigned fails;
static bool restart_due, restart_reset;
static const char *fault;
static uint32_t restart_t, restart_gap, restarts;
static struct touch pending;
static bool have_pending, sysinfo_done;
static uint16_t grid_w, grid_h;

static void line_low(unsigned pin)
{
	gpio_irq_ack(pin);
	attentions++;
	attention = true;
}

static void normal_mode(void)
{
	const uint8_t cmd[] = { 0x04, 0x00, 0x06, 0x00, 0x2f, 0x00, 0x1b, 0x00 };
	if (i2c_xfer(BUS, ADDR, cmd, sizeof cmd, NULL, 0))
		errors++;
}

/* Other reports that come first are read and dropped. */
static bool read_sysinfo(struct tma525_sysinfo *s)
{
	if (i2c_xfer(BUS, ADDR, tma525_get_sysinfo, sizeof tma525_get_sysinfo, NULL, 0))
		return false;
	uint8_t r[REPORT_MAX];
	for (int i = 0; i < SYSINFO_TRIES; i++) {
		delay_ms(2);
		if (gpio_get(GPIO_IRQ))
			continue;
		if (i2c_xfer(BUS, ADDR, NULL, 0, r, 2))
			return false;
		unsigned n = r[0] | r[1] << 8;
		if (n <= 2)
			continue;
		if (n > REPORT_MAX)
			n = REPORT_MAX;
		if (i2c_xfer(BUS, ADDR, NULL, 0, r, n))
			return false;
		if (tma525_sysinfo_parse(r, n, s))
			return true;
	}
	return false;
}

/* CS445A boots into its bootloader after reset; BL_LAUNCH_APP (0x3b)
 * starts the touch application. */
static void launch_app(void)
{
	static const uint8_t cmd[] = { 0x04, 0x00, 0x0b, 0x00, 0x40, 0x00, 0x01,
				       0x3b, 0x00, 0x00, 0x20, 0xc7, 0x17 };
	if (i2c_xfer(BUS, ADDR, cmd, sizeof cmd, NULL, 0))
		return;
	delay_ms(150);
	uint8_t r[REPORT_MAX];
	for (int i = 0; i < 4 && !gpio_get(GPIO_IRQ); i++) {
		if (i2c_xfer(BUS, ADDR, NULL, 0, r, 2))
			break;
		unsigned n = r[0] | r[1] << 8;
		if (n <= 2)
			continue;
		if (n > REPORT_MAX)
			n = REPORT_MAX;
		i2c_xfer(BUS, ADDR, NULL, 0, r, n);
	}
}

static bool start_app(struct tma525_sysinfo *s)
{
	if (read_sysinfo(s))
		return true;
	launch_app();
	return read_sysinfo(s);
}

static void check_size(void)
{
	static const char *const from[] = { [TMA525_GRID_BOARD] = "the board's",
					    [TMA525_GRID_SYSINFO] = "the controller's",
					    [TMA525_GRID_PANEL] = "the panel's" };
	struct tma525_sysinfo s;
	bool have = start_app(&s);
	if (have) {
		log_printf("touch: TMA525 %ux%u, %ux%u electrodes, panel id %02x, revision %08lx\n",
			   s.res_x, s.res_y, s.electrodes_x, s.electrodes_y, s.panel_id, s.revctrl);
		board_check_touch(&s);
	} else
		log_printf("touch: no system information from the TMA525\n");
	enum tma525_grid_from f = tma525_grid(have ? &s : NULL, board->touch_pins.grid_w,
					      board->touch_pins.grid_h, (uint16_t)fb.width,
					      (uint16_t)fb.height, &grid_w, &grid_h);
	log_printf("touch: grid %ux%u, %s\n", grid_w ? grid_w : (unsigned)fb.width,
		   grid_h ? grid_h : (unsigned)fb.height, from[f]);
}

static void pulse_reset(void)
{
	gpio_set(GPIO_RESET, 0);
	delay_ms(10);
	gpio_set(GPIO_RESET, 1);
}

static int wait_up(uint8_t len[2])
{
	for (int i = 0; i < 10; i++) {
		delay_ms(BOOT_WAIT_MS / 10);
		wdt_feed();
		if (!i2c_xfer(BUS, ADDR, NULL, 0, len, 2) && len[0])
			return 0;
	}
	return -6;
}

static bool tma_init(void)
{
	if (board->touch_pins.ldo && regulator_on(board->touch_pins.ldo, board->touch_pins.ldo_uv))
		log_printf("touch: ldo %u on not acknowledged\n", board->touch_pins.ldo);
	if (board->touch_pins.ldo_io &&
	    regulator_on(board->touch_pins.ldo_io, board->touch_pins.ldo_io_uv))
		log_printf("touch: ldo %u on not acknowledged\n", board->touch_pins.ldo_io);
	if (board->touch_pins.power_gpio) {
		gpio_set(board->touch_pins.power_gpio, 1);
		gpio_config(board->touch_pins.power_gpio, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	}
	gpio_config(GPIO_IRQ, 0, GPIO_INPUT, GPIO_PULL_UP, 2);
	gpio_set(GPIO_RESET, 1);
	gpio_config(GPIO_RESET, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	delay_ms(2);
	pulse_reset();
	int ret = i2c_init(BUS, board->touch_pins.i2c.sda, board->touch_pins.i2c.scl,
			   board->touch_pins.i2c.func, 400000);
	uint8_t len[2] = { 0 };
	if (!ret)
		ret = wait_up(len);
	up = !ret;
	fails = 0;
	restart_due = restart_reset = false;
	if (ret) {
		log_printf("touch: no answer from the TMA525 (%d)\n", ret);
		return false;
	}
	log_printf("touch: TMA525 up, first report %u bytes\n", len[0] | len[1] << 8);
	if (!sysinfo_done) {
		sysinfo_done = true;
		check_size();
	}
	gpio_irq_config(GPIO_IRQ, GPIO_IRQ_EDGE_FALLING, line_low);
	gpio_irq_enable(GPIO_IRQ, true);
	attention = !gpio_get(GPIO_IRQ);
	return true;
}

static bool decode(const uint8_t *r, unsigned n, struct touch *t)
{
	if (n < 7 || r[2] != REPORT_TOUCH)
		return false;
	unsigned count = r[5] & 0x1f;
	uint32_t now = time_ms();
	if (!count && (r[5] & PALM)) {
		*t = (struct touch){ TOUCH_PALM, last_x, last_y, false, now };
		was_down = false;
		return true;
	}
	if (count && n >= 17 && !EVENT(r[8]))
		return false;
	bool down = count && n >= 17 && (r[8] & TIP);
	if (down) {
		int first = r[9] | r[10] << 8, second = r[11] | r[12] << 8;
		bool xy = board->touch_pins.x_first;
		int x = xy ? first : second, y = xy ? second : first;
		if (grid_w)
			x = x * (int)fb.width / grid_w;
		if (grid_h)
			y = y * (int)fb.height / grid_h;
		last_x = x < (int)fb.width ? x : (int)fb.width - 1;
		last_y = y < (int)fb.height ? y : (int)fb.height - 1;
	}
	if (!down && !was_down)
		return false;
	*t = (struct touch){ down ? (was_down ? TOUCH_MOVE : TOUCH_DOWN) : TOUCH_UP, last_x, last_y,
			     down, now };
	was_down = down;
	return true;
}

static void fail(const char *why, bool reset, bool now)
{
	fault = why;
	restart_reset |= reset;
	if (++fails >= FAILS_MAX || now)
		restart_due = true;
}

static bool restart_waits(void)
{
	return !up || lent || deep || time_ms() - restart_t < restart_gap;
}

/* A CS445A that reset itself is left in its bootloader. */
static void restart_poll(void)
{
	if (!restart_due || restart_waits())
		return;
	log_printf("touch: restart %lu after %s (%u in a row, errors %lu)\n", restarts + 1, fault,
		   fails, errors);
	gpio_irq_enable(GPIO_IRQ, false);
	int ret = 0;
	uint8_t len[2];
	if (restart_reset) {
		pulse_reset();
		ret = wait_up(len);
	}
	struct tma525_sysinfo s;
	if (!ret && !start_app(&s))
		ret = -5;
	restarts++;
	restart_t = time_ms();
	restart_gap = !restart_gap                         ? RESTART_GAP_MS :
		      restart_gap * 2 > RESTART_GAP_MAX_MS ? RESTART_GAP_MAX_MS :
							     restart_gap * 2;
	gpio_irq_enable(GPIO_IRQ, true);
	attention = !gpio_get(GPIO_IRQ);
	if (ret) {
		log_printf("touch: restart failed (%d)\n", ret);
		fail("a failed restart", true, true);
		return;
	}
	fails = 0;
	restart_due = restart_reset = false;
	if (was_down && !have_pending) {
		pending = (struct touch){ TOUCH_UP, last_x, last_y, false, time_ms() };
		have_pending = true;
	}
	was_down = false;
}

static struct stroke fake;

static void tma_inject(int x0, int y0, int x1, int y1, uint32_t ms)
{
	if (!lent)
		stroke_start(&fake, x0, y0, x1, y1, ms);
}

static bool tma_poll(struct touch *t)
{
	if (lent)
		return false;
	restart_poll();
	if (have_pending) {
		*t = pending;
		have_pending = false;
		return true;
	}
	if (stroke_next(&fake, time_ms(), t))
		return true;
	if (!attention && gpio_get(GPIO_IRQ))
		return false;
	attention = false;
	bool low = !gpio_get(GPIO_IRQ);
	uint8_t r[REPORT_MAX];
	if (i2c_xfer(BUS, ADDR, NULL, 0, r, 2)) {
		errors++;
		fail("i2c errors", true, false);
		return false;
	}
	unsigned n = r[0] | r[1] << 8;
	if (!n && low)
		fail("a reset report", false, true);
	if (n <= 2)
		return false;
	if (n > REPORT_MAX)
		n = REPORT_MAX;
	if (i2c_xfer(BUS, ADDR, NULL, 0, r, n)) {
		errors++;
		fail("i2c errors", true, false);
		return false;
	}
	fails = 0;
	restart_gap = 0;
	if (!gpio_get(GPIO_IRQ))
		attention = true;
	return decode(r, n, t);
}

/* The line stays low while reports are left, with no edge to wake for
 * them. */
static uint32_t tma_next_ms(void)
{
	uint32_t next = !asleep && (attention || have_pending || fake.active) ? 1 : UINT32_MAX;
	if (restart_due && up && !lent && !deep) {
		uint32_t left = ms_left(restart_t, restart_gap, time_ms());
		if (left < next)
			next = left;
	}
	return next;
}

#ifndef SOC_AP_LINK
/* HID SET_POWER to the command register, the state in its first byte. */
static bool set_power(bool on)
{
	const uint8_t cmd[] = { 0x05, 0x00, on ? 0x00 : 0x01, 0x08 };
	if (i2c_xfer(BUS, ADDR, cmd, sizeof cmd, NULL, 0)) {
		errors++;
		return false;
	}
	return true;
}
#endif

/* Where the AP can take the controller it is left as it is. Elsewhere a
 * controller that is not to wake the watch sleeps until it is awake; its
 * reply waits behind the line. */
static void tma_asleep(bool on, bool wakes)
{
	asleep = on;
#ifndef SOC_AP_LINK
	if (!up || lent)
		return;
	if (on && !wakes && !deep) {
		if (!set_power(false))
			return;
		gpio_irq_enable(GPIO_IRQ, false);
		wake_pin_touch(false);
		deep = true;
		was_down = have_pending = false;
	} else if (!(on && !wakes) && deep) {
		bool woke = set_power(true);
		wake_pin_touch(true);
		deep = false;
		gpio_irq_enable(GPIO_IRQ, true);
		attention = !gpio_get(GPIO_IRQ);
		if (!woke)
			fail("a failed wake", true, true);
	}
#endif
}

/* As the vendor's firmware lets go of it: reset and interrupt lines
 * undriven and without pull. */
static void tma_lend(bool to_ap)
{
	if (to_ap == lent)
		return;
	lent = to_ap;
	if (!to_ap) {
		tma_init();
		return;
	}
	if (up)
		normal_mode();
	gpio_irq_enable(GPIO_IRQ, false);
	gpio_config(GPIO_RESET, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	gpio_config(GPIO_IRQ, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	attention = have_pending = was_down = fake.active = false;
}

static void tma_stats(uint32_t *att, uint32_t *err)
{
	*att = attentions;
	*err = errors;
}

const struct touch_driver touch_tma525 = {
	.init = tma_init,
	.poll = tma_poll,
	.asleep = tma_asleep,
	.stats = tma_stats,
	.lend = tma_lend,
	.next_ms = tma_next_ms,
	.inject = tma_inject,
};
