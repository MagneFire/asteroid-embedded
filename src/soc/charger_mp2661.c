/* MPS MP2661 switching charger on I2C, with the cell's numbers from the
 * board's fuel gauge, its fixed settings from the board and the rest as
 * the vendor's driver runs it. Its interrupt line pulses low on a change
 * of status or a fault; a fault stays latched until the fault register
 * is read.
 *
 * The chip ends the charge itself. The vendor counts an end at 4.35 V
 * and over 95 % as full: charging is switched off and the level shown as
 * 100 % until the cable goes, where the gauge is set to full, or until
 * the gauge falls to 90 %. Under 95 % charging is on again.
 *
 * The charge current goes by the cell's temperature from the PMIC's
 * thermistor input, in the vendor's bands: none under 0 C or from 45 C,
 * 42 mA up to 10 C, 127 mA to 15 C, 161 mA to 20 C and 450 mA above,
 * where it is stepped to 4.2 V first and 280 mA up to 4.395 V. A safety
 * timer that ran out in the coldest band is started again, twice at most.
 * Without a reading, charging is held off. */
#include "asteroid.h"
#include "board/board.h"
#include "soc/charge_policy.h"
#include "soc/mp2661.h"

#define BUS  (board->charger.i2c.bus)
#define ADDR (board->charger.i2c.addr)

#define STMR_MAX       3
#define ZONE1_MAX      9
#define ZONE1_EVERY_MS 600000

#define POLL_MS         60000
#define CABLE_POLL_MS   10000
#define CHARGER_TASK_MS 500
#define EMPTY_POLLS     2
/* The PM8916 linear charger's USB input suspend. */
#define LBC_USB_SUSP 0x1347

static bool device_asleep;
static bool ready, configured, cable_now, cable_told, was_done, full, full_off, no_temp;
static volatile bool irq_seen;
static int zone = MP2661_ZONE_NONE, last_temp;
static unsigned empty_polls, stmr_count, zone1_count;
static uint32_t poll_t, zone1_t, errors;
static uint8_t chg_stat;
static struct mp2661_step step;
static struct mp2661_target target = { MP2661_FULL_MV, 0, false };
/* What is in the chip, so that only changes are written. */
static int set_float = -1, set_ichg = -1, set_off = -1;

static int rd(uint8_t reg, uint8_t *v)
{
	int ret = i2c_reg_read(BUS, ADDR, reg, v, 1);
	if (ret)
		errors++;
	return ret;
}

static int wr(uint8_t reg, uint8_t v)
{
	int ret = i2c_reg_write(BUS, ADDR, reg, v);
	if (ret)
		errors++;
	return ret;
}

static int update(uint8_t reg, uint8_t mask, uint8_t v)
{
	uint8_t old;
	int ret = rd(reg, &old);
	return ret ? ret : wr(reg, (uint8_t)((old & ~mask) | v));
}

static bool gauge(struct gauge_reading *g)
{
	return board->fuel_gauge && board->fuel_gauge->read(g);
}

static bool hot_or_cold(void)
{
	return zone == MP2661_HOT || zone == MP2661_COLD;
}

/* Charging stays off until every fixed setting reads back. */
static bool configure(void)
{
	int ret = update(MP2661_POWER_ON, MP2661_POWER_ON_CHG_OFF, MP2661_POWER_ON_CHG_OFF);
	for (unsigned i = 0; !ret && i < board->charger.setup_n; i++) {
		const struct board_reg *s = &board->charger.setup[i];
		ret = s->mask ? update(s->reg, s->mask, s->value) : wr(s->reg, s->value);
	}
	for (unsigned i = 0; !ret && i < board->charger.setup_n; i++) {
		const struct board_reg *s = &board->charger.setup[i];
		uint8_t v;
		ret = rd(s->reg, &v);
		if (!ret && (v & (s->mask ? s->mask : 0xff)) != s->value) {
			log_printf("charger: reg %02x reads %02x, wrote %02x\n", s->reg, v,
				   s->value);
			ret = -EIO;
		}
	}
	if (!ret && board->charger.pmic_charger_off) {
		pmic_write(LBC_USB_SUSP, 1);
		if (!(pmic_read(LBC_USB_SUSP) & 1))
			ret = -EIO;
	}
	set_float = set_ichg = -1;
	set_off = ret ? -1 : 1;
	if (ret)
		log_printf("charger: setup failed (%d), charging off\n", ret);
	return !ret;
}

static void charging_off(bool off)
{
	if (update(MP2661_POWER_ON, MP2661_POWER_ON_CHG_OFF, off ? MP2661_POWER_ON_CHG_OFF : 0))
		set_off = -1;
	else
		set_off = off;
}

/* The limits for now, each written when it changes. A band without
 * charging leaves the current as it was. */
static void apply(bool have_gauge)
{
	int off = !configured || no_temp || hot_or_cold() || full_off || (cable_now && !have_gauge);
	if ((int)target.float_mv != set_float) {
		bool done =
			!update(MP2661_VREG, MP2661_VREG_MASK, mp2661_calc_vreg(target.float_mv));
		set_float = done ? (int)target.float_mv : -1;
	}
	if (target.ichg_ma && (int)target.ichg_ma != set_ichg) {
		bool done =
			!update(MP2661_ICHG, MP2661_ICHG_MASK, mp2661_calc_ichg(target.ichg_ma));
		set_ichg = done ? (int)target.ichg_ma : -1;
	}
	if (set_float < 0 || (target.ichg_ma && set_ichg < 0))
		off = 1;
	if (target.restart && !off && set_off == 0) {
		charging_off(true);
		delay_ms(MP2661_RESTART_MS);
	}
	target.restart = false;
	if (off != set_off)
		charging_off(off);
}

static void temperature(void)
{
	int t;
	if (!pmic_measure_battery_temp(&t)) {
		if (!no_temp)
			log_printf("charger: no temperature, charging held off\n");
		no_temp = true;
		return;
	}
	no_temp = false;
	if (board->fuel_gauge && board->fuel_gauge->host_temp)
		board->fuel_gauge->host_temp(t);
	if (mp2661_is_zone_due(t, last_temp, zone)) {
		int next_zone = mp2661_calc_zone(t, zone);
		last_temp = t;
		if (next_zone != zone) {
			log_printf("charger: %s C, charging %s\n", fmt_decidegrees(t),
				   next_zone == MP2661_HOT || next_zone == MP2661_COLD ?
					   "held off" :
					   "allowed");
			if (mp2661_calc_zone_ma(next_zone))
				target.ichg_ma = mp2661_calc_zone_ma(next_zone);
			zone = next_zone;
		}
	}
	if (t >= CHARGE_POWER_OFF_TEMP) {
		log_printf("charger: %s C, powering off\n", fmt_decidegrees(t));
		charging_off(true);
		power_off_arm();
		reboot();
	}
}

/* A safety timer that ran out, which the vendor starts again in the
 * coldest band or after long enough in it. */
static void faults(void)
{
	uint8_t f;
	if (rd(MP2661_FAULT, &f) || !(f & MP2661_FAULT_STMR))
		return;
	stmr_count++;
	log_printf("charger: safety timer ran out (%u), fault %02x\n", stmr_count, f);
	if (stmr_count >= STMR_MAX)
		return;
	if (zone == MP2661_ZONE1 || (zone1_count >= ZONE1_MAX && !hot_or_cold())) {
		target.restart = true;
		zone1_count = 0;
	}
}

static void cable_gone(void)
{
	if (full) {
		if (board->fuel_gauge && board->fuel_gauge->set_full)
			board->fuel_gauge->set_full();
		full = full_off = false;
	}
	stmr_count = zone1_count = 0;
	step = (struct mp2661_step){ 0 };
	was_done = false;
}

/* The end of a charge, the recharge and the step charging, with a cable in. */
static void charge_check(const struct gauge_reading *g, uint32_t now)
{
	bool done = chg_stat == MP2661_DONE;
	if (done && !was_done) {
		if (!full && mp2661_is_full(g->voltage_mv, g->percent)) {
			full = full_off = true;
			log_printf("charger: full at %lu%%, %lu mV\n", g->percent, g->voltage_mv);
		}
		stmr_count = zone1_count = 0;
	}
	was_done = done;
	if (full && g->percent <= MP2661_RECHARGE_PERCENT) {
		if (!hot_or_cold() && full_off) {
			log_printf("charger: charging again at %lu%%\n", g->percent);
			full_off = false;
		}
		if (g->percent <= MP2661_CLEAR_PERCENT)
			full = full_off = false;
	}
	if (zone == MP2661_ZONE4) {
		mp2661_step(&step, (int)g->voltage_mv, -g->current_ua / 1000, done || full,
			    &target);
	} else {
		step = (struct mp2661_step){ 0 };
		target.float_mv = MP2661_FULL_MV;
	}
	if (zone != MP2661_ZONE1 || chg_stat == MP2661_NOT_CHARGING || chg_stat == MP2661_DONE)
		zone1_t = now;
	else if (now - zone1_t >= ZONE1_EVERY_MS) {
		zone1_count++;
		zone1_t = now;
	}
}

static void check_empty(uint32_t percent)
{
	if (cable_now || percent) {
		empty_polls = 0;
		return;
	}
	if (++empty_polls < EMPTY_POLLS)
		return;
	log_printf("charger: battery empty, powering off\n");
	power_off_arm();
	reboot();
}

static void mp_poll(void)
{
	uint32_t now = time_ms();
	if (!ready)
		return;
	bool irq = irq_seen;
	if (!irq && now - poll_t < (cable_now || !configured ? CABLE_POLL_MS : POLL_MS))
		return;
	irq_seen = false;
	poll_t = now;
	uint8_t stat;
	bool c = cable_now;
	if (!rd(MP2661_STATUS, &stat)) {
		c = stat & MP2661_STATUS_PG;
		chg_stat = MP2661_STATUS_CHG(stat);
	}
	bool changed = c != cable_now;
	cable_now = c;
	if (changed || !configured)
		configured = configure();
	if (changed && !c)
		cable_gone();
	if (irq)
		faults();
	temperature();
	if (board->fuel_gauge)
		board->fuel_gauge->poll(changed);
	struct gauge_reading g;
	bool have = gauge(&g);
	if (cable_now && have)
		charge_check(&g, now);
	else if (!cable_now)
		zone1_t = now;
	apply(have);
	if (have)
		check_empty(g.percent);
}

static void irq_edge(unsigned n)
{
	gpio_irq_ack(n);
	irq_seen = true;
}

static void mp_init(void)
{
	gpio_config(board->charger.irq, 0, GPIO_INPUT, GPIO_PULL_UP, 2);
	if (board->charger.pmic_charger_off)
		pmic_write(LBC_USB_SUSP, 1);
	const struct board_i2c *b = &board->charger.i2c;
	if (i2c_init(b->bus, b->sda, b->scl, b->func, 100000))
		return;
	if (board->fuel_gauge && !board->fuel_gauge->init())
		log_printf("charger: no fuel gauge\n");
	ready = true;
	irq_seen = true;
	poll_t = time_ms();
	mp_poll();
	log_printf("charger: mp2661, %s, usb %u\n", configured ? "set up" : "not set up",
		   cable_now);
	cable_told = cable_now;
}

/* Asleep without a cable, the next look is when the cell could have
 * run empty since the newest reading. */
static uint32_t mp_next_ms(void)
{
	if (!ready)
		return UINT32_MAX;
	if (irq_seen)
		return 1;
	uint32_t now = time_ms(), gone = now - poll_t,
		 every = cable_now || !configured ? CABLE_POLL_MS : POLL_MS;
	struct gauge_reading g;
	uint32_t next;
	if (!device_asleep || cable_now || !configured || empty_polls || !gauge(&g))
		next = gone >= every ? 1 : every - gone;
	else
		next = ms_left(g.read_t,
			       charge_calc_empty_wait_ms(g.percent, g.current_ua,
							 board->charger.cell_mah),
			       now);
	return device_asleep && next < CHARGER_TASK_MS ? CHARGER_TASK_MS : next;
}

static uint32_t mp_percent(void)
{
	struct gauge_reading g;
	if (full && cable_now)
		return 100;
	return gauge(&g) ? g.percent : charge_calc_percent_from_mv(pmic_measure_battery_mv());
}

static bool mp_charging(void)
{
	uint8_t s;
	if (!ready || !cable_now || full || rd(MP2661_STATUS, &s))
		return false;
	return MP2661_STATUS_CHG(s) == MP2661_TRICKLE || MP2661_STATUS_CHG(s) == MP2661_FAST;
}

static bool mp_cable(void)
{
	return cable_now;
}

static void mp_cable_irq_init(void)
{
	gpio_irq_config(board->charger.irq, GPIO_IRQ_EDGE_FALLING, irq_edge);
	gpio_irq_enable(board->charger.irq);
	if (board->charger.mpm)
		wake_pin_falling(board->charger.mpm, true);
}

static bool mp_cable_irq(void)
{
	if (irq_seen)
		mp_poll();
	bool changed = cable_now != cable_told;
	cable_told = cable_now;
	return changed;
}

static uint32_t mp_mv(void)
{
	struct gauge_reading g;
	return gauge(&g) ? g.voltage_mv : pmic_measure_battery_mv();
}

static int32_t mp_ua(void)
{
	struct gauge_reading g;
	return gauge(&g) ? g.current_ua : 0;
}

static uint32_t mp_ua_age_ms(void)
{
	struct gauge_reading g;
	return gauge(&g) ? time_ms() - g.read_t : UINT32_MAX;
}

static const char *mp_status(void)
{
	static const char *const zones[] = { "cold",    "0-10 C", "10-15 C", "15-20 C",
					     "20-45 C", "hot",    "no band" };
	static char text[128];
	struct gauge_reading g = { 0 };
	bool have = gauge(&g);
	snprintf(
		text, sizeof text,
		"usb %u charging %u stat %u %s%s %s, %d mV %d mA, %s %lu%% %lu mV %s C, %lu errors",
		cable_now, mp_charging(), chg_stat,
		full     ? "full" :
		was_done ? "done" :
			   "",
		full_off ? " off" : "", zones[zone], set_float < 0 ? 0 : set_float,
		set_ichg < 0 ? 0 : set_ichg, have ? "gauge" : "no gauge", mp_percent(), mp_mv(),
		fmt_decidegrees(g.decidegrees), errors);
	return text;
}

static void mp_asleep(bool asleep)
{
	device_asleep = asleep;
	if (board->fuel_gauge && board->fuel_gauge->set_asleep)
		board->fuel_gauge->set_asleep(asleep);
}

const struct battery_driver battery_mp2661 = {
	.init = mp_init,
	.poll = mp_poll,
	.get_next_ms = mp_next_ms,
	.get_percent = mp_percent,
	.is_charging = mp_charging,
	.has_cable = mp_cable,
	.is_on_usb = mp_cable,
	.cable_irq_init = mp_cable_irq_init,
	.take_cable_irq = mp_cable_irq,
	.read_mv = mp_mv,
	.read_ua = mp_ua,
	.get_ua_age_ms = mp_ua_age_ms,
	.set_asleep = mp_asleep,
	.read_status = mp_status,
};
