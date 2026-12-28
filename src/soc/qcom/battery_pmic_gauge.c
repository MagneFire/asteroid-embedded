/* The battery of dory and lenok: the PM8226 charges the cell over USB
 * and a fuel gauge measures it, a MAX17050 on dory and the board's gauge
 * driver on lenok. dory's MAX17050 is set to take the cell's temperature
 * from the host, which the vendor reads at the PMIC's thermistor input
 * and writes in, so each look writes it too. The charger's own hot and
 * cold limits are off on these watches; LG's thermal table charges at
 * 4.1 V and 200 mA from 45 C, stops from 55 C and below -10 C, and goes
 * back to normal under 43 C and from -5 C. Its charger also takes 200 mA
 * off above the board's step-down voltage (4.25 V if not set), until the
 * cell is 200 mV under it again. With no reading of the thermistor,
 * charging is held off. */
#include "asteroid.h"
#include "board/board.h"
#include "soc/max17050.h"
#include "soc/charge_policy.h"
#include "soc/gauge_max17050.h"

#define POLL_MS      10000
#define WARM         450
#define HOT_STOP     550
#define HOT_RESUME   430
#define COLD_STOP    (-100)
#define COLD_RESUME  (-50)
#define WARM_MV      4100
#define WARM_MA      200
#define STEP_DOWN_MV (board->chg.step_down_mv ? board->chg.step_down_mv : 4250)
#define STEP_UP_MV   (STEP_DOWN_MV - 200u)
#define STEP_DOWN_MA 200

/* What the policy needs from a gauge. */
struct cell_gauge {
	bool (*probe)(void);
	void (*update)(void);
	uint32_t (*soc)(void);
	uint32_t (*voltage_mv)(void);
	void (*host_temp)(int decidegrees);
};

static const struct cell_gauge max17050 = { max17050_probe, max17050_update, max17050_get_soc,
					    max17050_read_cell_mv, max17050_host_temp };

static struct gauge_reading reading;
static bool have_reading;

static void fg_update(void)
{
	board->fuel_gauge->poll(true);
	have_reading = board->fuel_gauge->read(&reading);
}

static bool fg_probe(void)
{
	bool found = board->fuel_gauge->init();
	fg_update();
	return found;
}

/* Without a reading the PMIC's voltage, at a level that neither stops
 * nor finishes charging. */
static uint32_t fg_soc(void)
{
	return have_reading ? reading.percent : 50;
}

static uint32_t fg_mv(void)
{
	return have_reading ? reading.voltage_mv : pmic_measure_battery_mv();
}

static int32_t fg_ua(void)
{
	return have_reading ? reading.current_ua : 0;
}

static uint32_t fg_ua_age_ms(void)
{
	return have_reading ? time_ms() - reading.read_t : UINT32_MAX;
}

static const struct cell_gauge fuel_gauge = { fg_probe, fg_update, fg_soc, fg_mv, NULL };

static const struct cell_gauge *gauge = &max17050;
static bool too_hot, too_cold, warm, stepped, unread, cable;
static uint32_t poll_t;

static void limits(void)
{
	uint16_t ma = board->chg.ibat_max_ma;
	uint32_t mv = gauge->voltage_mv();
	stepped = stepped ? mv >= STEP_UP_MV : mv >= STEP_DOWN_MV;
	if (stepped)
		ma = (uint16_t)(ma - STEP_DOWN_MA);
	if (warm && ma > WARM_MA)
		ma = WARM_MA;
	pmic_charger_limits(warm ? WARM_MV : 0, ma == board->chg.ibat_max_ma ? 0 : ma);
}

static void temperature(void)
{
	int t;
	if (!pmic_measure_battery_temp(&t)) {
		if (!unread)
			log_printf("battery: no temperature, charging held off\n");
		unread = true;
		pmic_charger_inhibit(true);
		return;
	}
	unread = false;
	if (gauge->host_temp)
		gauge->host_temp(t);
	bool hot = too_hot ? t >= HOT_RESUME : t >= HOT_STOP;
	bool cold = too_cold ? t < COLD_RESUME : t <= COLD_STOP;
	bool w = warm ? t >= HOT_RESUME : t >= WARM;
	if (hot != too_hot || cold != too_cold || w != warm)
		log_printf("battery: %s C, charging %s\n", fmt_decidegrees(t),
			   hot || cold ? "held off" :
			   w           ? "reduced" :
					 "allowed");
	too_hot = hot;
	too_cold = cold;
	warm = w;
	pmic_charger_inhibit(hot || cold);
	limits();
	if (t >= CHARGE_POWER_OFF_TEMP) {
		log_printf("battery: %s C, powering off\n", fmt_decidegrees(t));
		power_off_arm();
		reboot();
	}
}

static void pg_init(void)
{
	pmic_charger_inhibit(true);
	pmic_charger_configure();
	bool found = gauge->probe();
	temperature();
	poll_t = time_ms();
	uint16_t status = gauge == &max17050 ? max17050_get_last_status() : 0;
	if (found && gauge == &max17050)
		log_printf("battery: max17050, %lu%%, status %04x%s\n", max17050_get_soc(), status,
			   max17050_has_lost_model(status) ? ", lost its cell model" : "");
}

static void fg_init(void)
{
	gauge = &fuel_gauge;
	pg_init();
}

/* The vendor's MAX17050 driver scales the gauge's 99 % to full, so the
 * charger resumes below that rather than at the first dip under 100 %. */
static void pg_poll(void)
{
	uint32_t now = time_ms();
	bool cable_in = vbus_is_present();
	if (cable_in && !cable)
		poll_t = now - POLL_MS;
	cable = cable_in;
	if (now - poll_t >= POLL_MS) {
		poll_t = now;
		temperature();
		gauge->update();
	}
	uint32_t soc = gauge == &max17050 ? gauge->soc() * 100 / 99 : gauge->soc();
	pmic_charger_poll(soc > 100 ? 100 : soc);
}

/* Only on the cable: off it, a look on the next wake is enough. */
static uint32_t pg_next_ms(void)
{
	if (!cable)
		return UINT32_MAX;
	uint32_t gone = time_ms() - poll_t;
	return gone >= POLL_MS ? 0 : POLL_MS - gone;
}

static const char *pg_status(void)
{
	static char text[160];
	int t = 0;
	bool read = pmic_measure_battery_temp(&t);
	uint16_t status = max17050_get_last_status();
	if (!read)
		snprintf(text, sizeof text,
			 "%s; gauge %lu%%, no temperature, status %04x, %u errors",
			 pmic_read_charger_status(), max17050_get_soc(), status,
			 max17050_get_errors());
	else
		snprintf(text, sizeof text, "%s; gauge %lu%%, %s C, status %04x, %u errors",
			 pmic_read_charger_status(), max17050_get_soc(), fmt_decidegrees(t), status,
			 max17050_get_errors());
	return text;
}

const struct battery_driver battery_pmic_max17050 = {
	.init = pg_init,
	.poll = pg_poll,
	.get_next_ms = pg_next_ms,
	.get_percent = max17050_get_soc,
	.is_charging = pmic_is_charging,
	.has_cable = vbus_is_present,
	.cable_irq_init = vbus_irq_init,
	.take_cable_irq = vbus_take_irq,
	.read_mv = max17050_read_cell_mv,
	.read_ua = max17050_read_cell_ua,
	.take_avg_ua = max17050_read_cell_avg_ua,
	.set_asleep = max17050_charge_log,
	.read_status = pg_status,
};

static const char *fg_status(void)
{
	static char text[160];
	int t = 0;
	bool read = pmic_measure_battery_temp(&t);
	char g[40] = "no gauge reading";
	if (have_reading)
		snprintf(g, sizeof g, "gauge %lu%% %lu mV", reading.percent, reading.voltage_mv);
	if (!read)
		snprintf(text, sizeof text, "%s; %s, no temperature", pmic_read_charger_status(),
			 g);
	else
		snprintf(text, sizeof text, "%s; %s, %s C", pmic_read_charger_status(), g,
			 fmt_decidegrees(t));
	return text;
}

const struct battery_driver battery_pmic_gauge = {
	.init = fg_init,
	.poll = pg_poll,
	.get_next_ms = pg_next_ms,
	.get_percent = fg_soc,
	.is_charging = pmic_is_charging,
	.has_cable = vbus_is_present,
	.cable_irq_init = vbus_irq_init,
	.take_cable_irq = vbus_take_irq,
	.read_mv = fg_mv,
	.read_ua = fg_ua,
	.get_ua_age_ms = fg_ua_age_ms,
	.read_status = fg_status,
};
