#include "asteroid.h"
#include "board/board.h"
#include "soc/charge_policy.h"
#include "soc/max77836.h"
#include "batt_therm.h"

#define ADDR          MAX77836_MUIC_ADDR
#define POLL_MS       60000
#define CABLE_POLL_MS 1000
#define EMPTY_MV      3400
#define EMPTY_POLLS   2
#define TEMP_MS       30000
/* The policy's own limits are another cell's. */
#define ROOM_TEMP 250

static bool ready, configured, cable_now, cable_told, on, eoc, full_told, poll_soon, fault,
	device_asleep, temp_stop = true;
static uint8_t status3;
static uint32_t poll_t, errors, empty_polls, temp_t;
static int temp;
static struct charge_policy policy;
static struct batt_limit limit = { .unread = 1 };

static int check(const struct board_reg *s)
{
	uint8_t v;
	uint8_t mask = s->mask ? s->mask : 0xff;
	int ret = max77836_read(ADDR, s->reg, &v, 1);
	if (!ret && (v & mask) != s->value) {
		log_printf("charger: reg %02x reads %02x, wrote %02x\n", s->reg, v, s->value);
		ret = -EIO;
	}
	return ret;
}

static bool switch_told, back_told;

static bool switch_to(bool want)
{
	int ret = max77836_update(ADDR, MAX77836_CHGCTRL2, MAX77836_CHGCTRL2_ON,
				  want ? MAX77836_CHGCTRL2_ON : 0);
	if (ret) {
		errors++;
		if (!switch_told)
			log_printf("charger: not switched %s (%d)\n", want ? "on" : "off", ret);
		switch_told = true;
		return false;
	}
	switch_told = false;
	on = want;
	return true;
}

/* STATUS3 reads CGMBC with the switch off too. */
static void keep_off(void)
{
	uint8_t v;
	if (on || max77836_read(ADDR, MAX77836_CHGCTRL2, &v, 1) || !(v & MAX77836_CHGCTRL2_ON))
		return;
	if (!back_told)
		log_printf("charger: on by itself (chgctrl2 %02x), switching off\n", v);
	back_told = true;
	switch_to(false);
}

static bool configure(void)
{
	int ret = 0;
	for (unsigned i = 0; !ret && i < board->charger.setup_n; i++) {
		const struct board_reg *s = &board->charger.setup[i];
		ret = max77836_update(ADDR, s->reg, s->mask ? s->mask : 0xff, s->value);
	}
	for (unsigned i = 0; !ret && i < board->charger.setup_n; i++)
		ret = check(&board->charger.setup[i]);
	if (ret) {
		errors++;
		log_printf("charger: setup failed (%d), charging off\n", ret);
	}
	return !ret;
}

static bool set_up(void)
{
	return (configured || !on || switch_to(false)) && configure();
}

static bool gauge(struct gauge_reading *g)
{
	return board->fuel_gauge && board->fuel_gauge->read(g);
}

static void max77836_chg_init(void)
{
	if (!max77836_is_present() || !board->charger.setup_n) {
		log_printf("charger: no MAX77836\n");
		return;
	}
	ready = on = true;
	configured = set_up();
	if (board->fuel_gauge && !board->fuel_gauge->init())
		log_printf("charger: no fuel gauge\n");
	cable_now = cable_told = vbus_is_present();
	log_printf("charger: MAX77836 %s, cable %u\n", configured ? "set up" : "not set up",
		   cable_now);
	poll_soon = true;
}

static void check_empty(const struct gauge_reading *g)
{
	if (cable_now || (g->percent && g->voltage_mv >= EMPTY_MV)) {
		empty_polls = 0;
		return;
	}
	if (++empty_polls < EMPTY_POLLS)
		return;
	log_printf("charger: battery empty (%lu %%, %lu mV), powering off\n", g->percent,
		   g->voltage_mv);
	power_off_arm();
	reboot();
}

static const char *temp_text(void)
{
	static char text[24];
	if (limit.unread)
		return "no temperature";
	snprintf(text, sizeof text, "%s C%s", fmt_decidegrees(temp),
		 limit.hot  ? ", too hot" :
		 limit.cold ? ", too cold" :
			      "");
	return text;
}

static void temperature(uint32_t now, bool changed)
{
	if (!changed && !limit.unread && now - temp_t < TEMP_MS)
		return;
	temp_t = now;
	struct batt_limit was = limit;
	if (changed)
		limit.hot = limit.cold = false;
	bool read = pmic_measure_battery_temp(&temp);
	temp_stop = batt_limit_step(&limit, read, temp);
	if (limit.hot != was.hot || limit.cold != was.cold || !limit.unread != !was.unread)
		log_printf("charger: %s, charging %s\n", temp_text(),
			   temp_stop ? "held off" : "allowed");
	if (read && board->fuel_gauge && board->fuel_gauge->host_temp)
		board->fuel_gauge->host_temp(temp);
}

static void decide(uint32_t now, bool have, const struct gauge_reading *g)
{
	struct charge_input in = {
		.now = now,
		.valid = have,
		.temp = ROOM_TEMP,
		.percent = have ? g->percent : 0,
		.voltage_mv = have ? g->voltage_mv : 0,
	};
	bool stop = charge_policy_step(&policy, &in);
	bool want = configured && have && cable_now && !stop && !fault && !temp_stop;
	for (unsigned i = 0; want && !on && i < board->charger.setup_n; i++)
		if (check(&board->charger.setup[i]))
			want = configured = false;
	if (want != on && switch_to(want))
		log_printf("charger: charging %s (%lu %%, %lu mV%s)\n", want ? "on" : "off",
			   in.percent, in.voltage_mv,
			   !have           ? ", gauge not believed" :
			   policy.complete ? ", complete" :
					     "");
}

static void max77836_chg_poll(void)
{
	if (!ready)
		return;
	uint32_t now = time_ms();
	poll_soon = false;
	poll_t = now;
	bool cable = vbus_is_present(), changed = cable != cable_now;
	cable_now = cable;
	if (changed) {
		full_told = back_told = false;
		configured = set_up();
	} else if (!configured) {
		configured = set_up();
	}
	keep_off();
	bool read = !max77836_read(ADDR, MAX77836_STATUS3, &status3, 1);
	errors += !read;
	bool f = !read || (status3 & (MAX77836_STATUS3_OVP | MAX77836_STATUS3_CHGERR));
	if (f != fault)
		log_printf("charger: %s (status3 %02x%s)\n",
			   f ? "fault, charging off" : "fault gone", status3,
			   read ? "" : ", not read");
	fault = f;
	temperature(now, changed);
	eoc = on && read && (status3 & MAX77836_STATUS3_EOC);
	if (board->fuel_gauge) {
		board->fuel_gauge->poll(changed);
		if (eoc && !full_told && board->fuel_gauge->set_full) {
			full_told = true;
			board->fuel_gauge->set_full();
		}
	}
	struct gauge_reading g;
	bool have = gauge(&g);
	decide(now, have, &g);
	if (board->fuel_gauge && board->fuel_gauge->charging)
		board->fuel_gauge->charging(on && !eoc);
	if (have)
		check_empty(&g);
}

static uint32_t poll_ms(void)
{
	return cable_now || !configured ? CABLE_POLL_MS : POLL_MS;
}

static uint32_t max77836_chg_next_ms(void)
{
	if (!ready)
		return UINT32_MAX;
	if (poll_soon)
		return 1;
	uint32_t now = time_ms(), gone = now - poll_t, wait = poll_ms();
	struct gauge_reading g;
	if (device_asleep && !cable_now && configured && !empty_polls && gauge(&g)) {
		uint32_t empty =
			charge_calc_empty_wait_ms(g.percent, g.current_ua, board->charger.cell_mah);
		wait = empty > wait ? empty : wait;
	}
	return gone >= wait ? 1 : wait - gone;
}

static uint32_t max77836_chg_percent(void)
{
	struct gauge_reading g;
	return gauge(&g) ? g.percent : 50;
}

static bool max77836_chg_charging(void)
{
	return ready && on && cable_now && !eoc;
}

static bool max77836_chg_cable(void)
{
	return max77836_is_present() && vbus_is_present();
}

static bool max77836_chg_usb(void)
{
	return max77836_is_on_usb();
}

static void max77836_chg_cable_irq_init(void)
{
	vbus_irq_init();
}

static bool max77836_chg_cable_irq(void)
{
	if (vbus_take_irq() && ready)
		max77836_chg_poll();
	bool changed = cable_now != cable_told;
	cable_told = cable_now;
	return changed;
}

static uint32_t max77836_chg_mv(void)
{
	struct gauge_reading g;
	return gauge(&g) ? g.voltage_mv : 0;
}

static int32_t max77836_chg_ua(void)
{
	struct gauge_reading g;
	return gauge(&g) ? g.current_ua : 0;
}

static uint32_t max77836_chg_ua_age_ms(void)
{
	struct gauge_reading g;
	return gauge(&g) ? time_ms() - g.read_t : UINT32_MAX;
}

static void max77836_chg_asleep(bool asleep)
{
	device_asleep = asleep;
}

static const char *max77836_chg_status(void)
{
	static char text[144];
	struct gauge_reading g = { 0 };
	bool have = gauge(&g);
	snprintf(
		text, sizeof text,
		"cable %u usb %u charging %u eoc %u status3 %02x, %s, %s %lu%% %lu mV, %lu+%lu errors",
		cable_now, max77836_is_on_usb(), max77836_chg_charging(), eoc, status3, temp_text(),
		have ? "gauge" : "no gauge", have ? g.percent : 0, g.voltage_mv, errors,
		max77836_get_errors());
	return text;
}

const struct battery_driver battery_max77836 = {
	.init = max77836_chg_init,
	.poll = max77836_chg_poll,
	.get_next_ms = max77836_chg_next_ms,
	.get_percent = max77836_chg_percent,
	.is_charging = max77836_chg_charging,
	.has_cable = max77836_chg_cable,
	.is_on_usb = max77836_chg_usb,
	.cable_irq_init = max77836_chg_cable_irq_init,
	.take_cable_irq = max77836_chg_cable_irq,
	.read_mv = max77836_chg_mv,
	.read_ua = max77836_chg_ua,
	.get_ua_age_ms = max77836_chg_ua_age_ms,
	.set_asleep = max77836_chg_asleep,
	.read_status = max77836_chg_status,
};
