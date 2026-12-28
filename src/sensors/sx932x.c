/* beluga's SX932x on IOM0, read as the wear sensor. The setup is the
 * vendor firmware's, without its factory calibration and with the
 * interrupt masked: the line cannot wake the watch, and the main loop
 * reads the proximity status at most every POLL_MS. The chip is first
 * set up on a pass, never at the start, as the AP may have the bus
 * then; while the AP has it nothing touches the chip, and it is set up
 * again once the bus is back. Turned off, the chip stops scanning.
 *
 * The chip compensates for what it senses when set up, so set up on
 * the wrist it would read off: it says off only after it has read worn
 * since, and nothing until the compensation is done. A reading counts
 * once the next one agrees. */
#include "asteroid.h"
#include "board/board.h"
#include "power.h"
#include "sensors/sx932x.h"

#define BUS          (board->wear_i2c.bus)
#define ADDR         (board->wear_i2c.addr)
#define BUS_HZ       400000
#define RESET_MS     60
#define SETUP_MS     20
#define POLL_MS      1000
#define ASLEEP_MS    5000
#define DEEP_MS      15000
#define RETRY_MS     1000
#define RETRY_MAX_MS 64000
#define IRQ_SRC      0x00

/* The vendor's table, in its order, with the interrupt mask 0 and
 * without the calibration in 0x46-0x49. */
static const uint8_t setup[][2] = {
	{ 0x03, 0x00 },
	{ SX932X_IRQ_MSK, 0x00 },
	{ 0x06, 0x00 },
	{ 0x07, 0x80 },
	{ 0x08, 0x00 },
	{ 0x10, 0x14 },
	{ 0x14, 0x00 },
	{ 0x15, 0x00 },
	{ 0x20, 0x00 },
	{ 0x23, 0x00 },
	{ 0x24, 0x21 },
	{ 0x26, 0x00 },
	{ 0x27, 0x21 },
	{ 0x28, 0x09 },
	{ 0x29, 0x29 },
	{ 0x2a, 0x1a },
	{ 0x2b, 0x00 },
	{ 0x2c, 0x12 },
	{ 0x2d, 0x0f },
	{ 0x30, 0x08 },
	{ 0x31, 0x09 },
	{ 0x32, 0x10 },
	{ 0x33, 0x20 },
	{ 0x34, 0x0c },
	{ 0x35, 0x15 },
	{ 0x36, 0x2d },
	{ 0x37, 0x18 },
	{ 0x40, 0x00 },
	{ 0x41, 0x00 },
	{ 0x42, 0x1c },
	{ 0x43, 0x3a },
	{ 0x44, 0x3a },
	{ 0x45, 0x04 },
	{ 0x46, 0x00 },
	{ 0x47, 0x00 },
	{ 0x48, 0x00 },
	{ 0x49, 0x00 },
	{ 0x4a, 0xaa },
	{ 0x4b, 0xf2 },
	{ 0x4c, 0x00 },
	{ 0x4d, 0x00 },
	{ 0x4e, 0x80 },
	{ 0x4f, 0x0c },
	{ 0x50, 0x00 },
	{ 0x51, 0x00 },
	{ 0x52, 0x00 },
	{ 0x53, 0x00 },
	{ 0x54, 0x00 },
	{ SX932X_GNRL_CTRL1, SX932X_CTRL1_OFF },
	{ SX932X_GNRL_CTRL1, SX932X_CTRL1_OFF | SX932X_PHASES },
};

/* absent: a chip of another ID, left alone; settled: compensated since
 * the set-up; sampled: a status read since it; off: turned off, and
 * stopped once the chip has been told. worn: the status that counts, -1
 * before one; next: the last one read. */
static bool ready, absent, tried, settled, sampled, seen_worn, off, stopped;
static int worn = -1, next = -1;
static uint8_t chip_id, stat0;
static uint32_t read_t, retry_t, retry_ms = RETRY_MS, reads, errors, setups, misses;

bool sx932x_is_id_ok(uint8_t chip)
{
	return chip == 0x22 || chip == 0x23 || chip == 0x24;
}

int sx932x_worn(uint8_t v)
{
	return (v & SX932X_PHASES) != 0;
}

static int find(void)
{
	int ret = i2c_init(BUS, board->wear_i2c.sda, board->wear_i2c.scl, board->wear_i2c.func,
			   BUS_HZ);
	return ret ? ret : i2c_reg_read(BUS, ADDR, SX932X_WHOAMI, &chip_id, 1);
}

static bool start(void)
{
	uint8_t v;
	int ret = find();
	if (ret) {
		if (!misses++)
			log_printf("wear: sx932x not found (%d)\n", ret);
		return false;
	}
	if (!sx932x_is_id_ok(chip_id)) {
		absent = true;
		log_printf("wear: id %02x is no sx932x, left alone\n", chip_id);
		return false;
	}
	ret = i2c_reg_write(BUS, ADDR, SX932X_RESET, SX932X_RESET_CODE);
	if (!ret)
		delay_ms(RESET_MS);
	for (unsigned i = 0; !ret && i < ARRAY_SIZE(setup); i++)
		ret = i2c_reg_write(BUS, ADDR, setup[i][0], setup[i][1]);
	if (!ret) {
		delay_ms(SETUP_MS);
		ret = i2c_reg_read(BUS, ADDR, IRQ_SRC, &v, 1);
	}
	if (ret) {
		errors++;
		log_printf("wear: sx932x %02x setup failed (%d)\n", chip_id, ret);
		return false;
	}
	setups++;
	seen_worn = settled = sampled = false;
	log_printf("wear: sx932x %02x set up\n", chip_id);
	return true;
}

static void lost(void)
{
	ready = false;
	worn = next = -1;
}

static void retry_later(uint32_t now, bool longer)
{
	tried = true;
	retry_t = now;
	if (longer)
		retry_ms = retry_ms < RETRY_MAX_MS / 2 ? 2 * retry_ms : RETRY_MAX_MS;
}

static bool retry_due(uint32_t now)
{
	return !tried || now - retry_t >= retry_ms;
}

/* The AP may set the chip up as it likes, and it hands the bus back
 * with nothing to wait for. */
static bool lent_out(void)
{
	if (!device_get_state().lent)
		return false;
	lost();
	tried = stopped = false;
	retry_ms = RETRY_MS;
	return true;
}

static bool sx_init(void)
{
	return ADDR != 0;
}

/* A failed read before any since the set-up waits longer each time,
 * like a failed set-up. */
static void sx_poll(void)
{
	uint32_t now = time_ms();
	if (lent_out() || absent || off)
		return;
	if (!ready) {
		if (!retry_due(now))
			return;
		ready = start();
		if (!ready) {
			retry_later(now, true);
			return;
		}
		read_t = now - POLL_MS;
	}
	if (now - read_t < POLL_MS)
		return;
	read_t = now;
	uint8_t s = 0, comp = 0;
	int ret = settled ? 0 : i2c_reg_read(BUS, ADDR, SX932X_STAT2, &comp, 1);
	if (!ret && (comp & SX932X_COMPSTAT))
		return;
	if (!ret)
		ret = i2c_reg_read(BUS, ADDR, SX932X_STAT0, &s, 1);
	if (ret) {
		errors++;
		lost();
		retry_later(now, !sampled);
		return;
	}
	settled = sampled = true;
	retry_ms = RETRY_MS;
	reads++;
	stat0 = s;
	int w = sx932x_worn(s);
	if (w != worn && w == next) {
		log_printf("wear: %s, stat0 %02x\n", w ? "worn" : "not worn", s);
		worn = w;
		seen_worn |= w;
	}
	next = w;
}

/* Off, the phases stop once the bus is the watch's; on, the next pass
 * sets the chip up again. */
static void sx_set_enabled(bool enabled)
{
	uint32_t now = time_ms();
	if (enabled || !off) {
		if (enabled == !off)
			return;
		off = !enabled;
		stopped = tried = false;
		retry_ms = RETRY_MS;
		lost();
		if (enabled)
			return;
	}
	if (lent_out() || stopped || absent || !retry_due(now))
		return;
	int ret = find();
	if (!ret && !sx932x_is_id_ok(chip_id)) {
		absent = true;
		log_printf("wear: id %02x is no sx932x, left alone\n", chip_id);
		return;
	}
	if (!ret)
		ret = i2c_reg_write(BUS, ADDR, SX932X_GNRL_CTRL1, SX932X_CTRL1_OFF);
	if (ret) {
		errors++;
		retry_later(now, true);
		return;
	}
	stopped = true;
	log_printf("wear: sx932x %02x stopped\n", chip_id);
}

static int sx_on_wrist(void)
{
	return !ready ? -1 : worn == 1 ? 1 : worn == 0 && seen_worn ? 0 : -1;
}

/* Asleep, wake every ASLEEP_MS for a status read (DEEP_MS on a shelf),
 * or POLL_MS while compensating or confirming a changed reading. */
static uint32_t sx_next_ms(void)
{
	if (device_get_state().lent || absent || off)
		return UINT32_MAX;
	if (!ready)
		return tried ? ms_left(retry_t, retry_ms, time_ms()) : UINT32_MAX;
	uint32_t period = !settled || worn != next                      ? POLL_MS :
			  power_off_wrist_get_state() == OFF_WRIST_DEEP ? DEEP_MS :
									  ASLEEP_MS;
	return ms_left(read_t, period, time_ms());
}

/* Each scanned phase's useful and diff counts, read for the console. */
static void sx_status(say_fn say)
{
	say("wear: sx932x %02x %s, stat0 %02x worn %d, %lu set-ups %lu reads %lu errors\n", chip_id,
	    absent                  ? "left alone" :
	    device_get_state().lent ? "lent" :
	    off                     ? (stopped ? "stopped" : "off") :
	    ready && !settled       ? "compensating" :
	    ready                   ? "running" :
				      "not set up",
	    stat0, sx_on_wrist(), setups, reads, errors);
	if (!ready || device_get_state().lent)
		return;
	for (uint8_t ph = 0; ph < 4; ph++) {
		uint8_t b[4];
		if (!(SX932X_PHASES & 1 << ph))
			continue;
		if (i2c_reg_write(BUS, ADDR, SX932X_PHASE_SEL, ph) ||
		    i2c_reg_read(BUS, ADDR, SX932X_USEFUL, &b[0], 1) ||
		    i2c_reg_read(BUS, ADDR, SX932X_USEFUL + 1, &b[1], 1) ||
		    i2c_reg_read(BUS, ADDR, SX932X_DIFF, &b[2], 1) ||
		    i2c_reg_read(BUS, ADDR, SX932X_DIFF + 1, &b[3], 1))
			return;
		say("wear: phase %u useful %d diff %d\n", ph, (int16_t)(b[0] << 8 | b[1]),
		    (int16_t)(b[2] << 8 | b[3]));
	}
}

const struct wear_driver wear_sx932x = {
	.init = sx_init,
	.poll = sx_poll,
	.set_enabled = sx_set_enabled,
	.get_on_wrist = sx_on_wrist,
	.get_next_ms = sx_next_ms,
	.status = sx_status,
};
