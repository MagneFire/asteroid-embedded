/* The PM660's charger (SMB2 at 0x1000-0x1600) and fuel gauge (FG Gen3 at
 * 0x4000-0x4400), on SPMI slave 0. The bootloader has loaded the gauge's
 * cell profile, so only its live registers are read here. The charger is
 * set the way OPPO's driver sets it from the battery temperature, with
 * its hardware JEITA limits left as they are. A finished charge restarts
 * below the zone's recharge voltage by toggling the charge enable, as
 * smb-lib does after a JEITA change. */
#include "asteroid.h"
#include "power.h"
#include "soc/charge_policy.h"
#include "soc/qcom/pm660_charge.h"

#define FG_MONOTONIC_SOC 0x4009
#define FG_BATT_TEMP     0x4150
#define FG_THERM_C1      0x415c
#define FG_VBATT         0x41a0
#define FG_IBATT         0x41a2
#define CHGR_STATUS_1    0x1006
#define CHGR_STATUS_2    0x1007
#define CHGR_ENABLE_CMD  0x1042
#define CHGR_CFG2        0x1051
#define CHGR_FCC         0x1061
#define CHGR_FV          0x1070
#define USBIN_APSD       0x1308
#define CMD_APSD         0x1341
#define USBIN_LOAD_CFG   0x1365
#define USBIN_ICL_OPTS   0x1366
#define USBIN_ICL        0x1370
#define MISC_ICL_STATUS  0x1607
#define MISC_WD_CFG2     0x1653
#define CHARGE_ENABLE    BIT(0)
#define CHG_EN_BY_PIN    (BIT(7) | BIT(6))
#define BITE_STOPS_CHG   BIT(7)
#define ICL_OVERRIDE     BIT(4)
#define ICL_OVERRIDE_CMD BIT(1)
#define USBIN_HC_MODE    BIT(0)

#define SOC_TRIES      5
#define CABLE_POLL_MS  10000
#define POLL_MS        60000
#define EMPTY_READINGS 2

static const struct pm660_cell *cell;
static struct hub_gauge reading;
static struct pm660_limits limits;
static bool ready, polled, have, cable, cable_told, set;
static uint32_t poll_t, errors;
static unsigned empty_readings;
static uint8_t status1, status2;

/* A masked write that has to read back, outside the 0xa0-0xff range
 * that needs SEC_ACCESS. */
static bool put(uint32_t reg, uint8_t mask, uint8_t v)
{
	uint8_t old;
	if (spmi_read(reg, &old, 1))
		return false;
	if ((old & mask) != v) {
		uint8_t n = (uint8_t)((old & ~mask) | v);
		if (spmi_write(reg, &n, 1) || spmi_read(reg, &old, 1))
			return false;
	}
	return (old & mask) == v;
}

static void charge_off(void)
{
	set = false;
	bool ok = put(CHGR_CFG2, CHG_EN_BY_PIN, 0);
	if (!put(CHGR_ENABLE_CMD, CHARGE_ENABLE, 0) || !ok)
		errors++;
}

static bool apply(const struct pm660_limits *l)
{
	if (!l->charge) {
		charge_off();
		return true;
	}
	if (!put(CHGR_CFG2, CHG_EN_BY_PIN, 0) || !put(CHGR_FCC, 0xff, pm660_fcc_code(l->ma)) ||
	    !put(CHGR_FV, 0xff, pm660_fv_code(l->float_mv))) {
		charge_off();
		errors++;
		return false;
	}
	set = put(CHGR_ENABLE_CMD, CHARGE_ENABLE, CHARGE_ENABLE);
	if (!set)
		errors++;
	return set;
}

/* Left to itself the charger takes 100 mA from a computer's port until
 * told the port was enumerated. OPPO's smb-lib sets the limit in
 * high-current mode instead, kept over APSD's, at least 500 mA.
 * USBIN_LOAD_CFG's override is the one for after APSD; with APSD done
 * before we get here, the ICL status stays at 100 mA without the
 * override command as well. */
static void set_input(void)
{
	uint8_t apsd, cmd;
	if (spmi_read(USBIN_APSD, &apsd, 1) ||
	    !put(USBIN_ICL, 0xff, pm660_icl_code(pm660_usb_icl_ma(cell, apsd))) ||
	    !put(USBIN_LOAD_CFG, ICL_OVERRIDE, ICL_OVERRIDE) ||
	    !put(USBIN_ICL_OPTS, USBIN_HC_MODE, USBIN_HC_MODE) || spmi_read(CMD_APSD, &cmd, 1)) {
		errors++;
		return;
	}
	if (cmd & ICL_OVERRIDE_CMD)
		return;
	/* Without APSD_RERUN, which would start detection again. */
	cmd = ICL_OVERRIDE_CMD;
	if (spmi_write(CMD_APSD, &cmd, 1))
		errors++;
}

/* The monotonic SoC has a copy beside it; a reading counts once both agree. */
static bool read_soc(uint8_t *raw)
{
	for (unsigned i = 0; i < SOC_TRIES; i++) {
		uint8_t b[2];
		if (spmi_read(FG_MONOTONIC_SOC, b, 2))
			return false;
		if (b[0] == b[1]) {
			*raw = b[0];
			return true;
		}
	}
	return false;
}

static bool read_gauge(struct hub_gauge *g)
{
	uint8_t soc, t[2], v[2], i[2];
	if (!read_soc(&soc) || spmi_read(FG_BATT_TEMP, t, 2) || spmi_read(FG_VBATT, v, 2) ||
	    spmi_read(FG_IBATT, i, 2))
		return false;
	g->percent = pm660_fg_percent(soc);
	g->decidegrees = pm660_fg_decidegrees(t[0], t[1]);
	g->mv = pm660_fg_mv(v[0], v[1]);
	g->ua = pm660_fg_ua(i[0], i[1]);
	g->t_ms = time_ms();
	return true;
}

static uint32_t wait_ms(void)
{
	if (cable || power_awake() || !have || empty_readings)
		return cable ? CABLE_POLL_MS : POLL_MS;
	return charge_empty_wait_ms(reading.percent, reading.ua, cell->mah);
}

static const char *decidegrees_str(int t)
{
	static char s[16];
	unsigned u = (unsigned)(t < 0 ? -t : t);
	snprintf(s, sizeof s, "%s%u.%u", t < 0 ? "-" : "", u / 10, u % 10);
	return s;
}

static void check_temp(bool valid)
{
	int t = reading.decidegrees;
	if (valid && t >= CHARGE_POWER_OFF_TEMP) {
		log_printf("battery: %s C, powering off\n", decidegrees_str(t));
		charge_off();
		power_off_arm();
		reboot();
	}
	struct pm660_limits l = { 0 };
	if (valid)
		pm660_limits(cell, t, &l);
	bool news = l.charge != limits.charge || l.ma != limits.ma || l.float_mv != limits.float_mv;
	if (news && !valid)
		log_printf("battery: no temperature, charging held off\n");
	else if (news)
		log_printf("battery: %s C, charging %s, %u mA to %u mV\n", decidegrees_str(t),
			   l.charge ? "allowed" : "held off", l.ma, l.float_mv);
	limits = l;
}

static void recharge(void)
{
	if (!set || !pm660_chg_done(status1) || reading.mv >= limits.recharge_mv)
		return;
	log_printf("battery: %lu mV, charging again\n", reading.mv);
	if (!put(CHGR_ENABLE_CMD, CHARGE_ENABLE, 0) ||
	    !put(CHGR_ENABLE_CMD, CHARGE_ENABLE, CHARGE_ENABLE))
		errors++;
}

/* Nothing else powers the watch off before the cell runs flat. */
static void check_empty(void)
{
	if (cable || reading.percent) {
		empty_readings = 0;
		return;
	}
	if (++empty_readings < EMPTY_READINGS)
		return;
	log_printf("battery: empty (%lu mV), powering off\n", reading.mv);
	power_off_arm();
	reboot();
}

static void pm660_poll(void)
{
	if (!ready)
		return;
	uint32_t now = time_ms();
	bool c = vbus_present();
	bool changed = c != cable;
	cable = c;
	if (polled && !changed && now - poll_t < wait_ms())
		return;
	polled = true;
	poll_t = now;
	struct hub_gauge g;
	bool fresh = read_gauge(&g);
	if (fresh) {
		reading = g;
		have = true;
	} else {
		errors++;
	}
	status1 = pmic_read(CHGR_STATUS_1);
	status2 = pmic_read(CHGR_STATUS_2);
	check_temp(fresh && charge_temp_plausible(g.decidegrees));
	if (cable)
		set_input();
	apply(&limits);
	if (fresh) {
		recharge();
		check_empty();
	}
}

static void pm660_init(void)
{
	cell = board->gauge.pm660_cell;
	if (!pmic_pm660() || !cell) {
		log_printf("battery: no PM660 cell\n");
		return;
	}
	/* As qpnp-fg-gen3 and qpnp-smb2 set them at probe. */
	if (spmi_write(FG_THERM_C1, cell->therm_coeffs, sizeof cell->therm_coeffs) ||
	    !put(MISC_WD_CFG2, BITE_STOPS_CHG, 0))
		errors++;
	charge_off();
	ready = true;
	polled = false;
	cable = cable_told = vbus_present();
	pm660_poll();
	log_printf("battery: pm660 %s, %u mAh, %lu%% %lu mV, charger %s\n", cell->name, cell->mah,
		   reading.percent, reading.mv, pm660_chg_state(status1));
}

static uint32_t pm660_next_ms(void)
{
	if (!ready)
		return UINT32_MAX;
	return ms_left(poll_t, wait_ms(), time_ms());
}

static uint32_t pm660_percent(void)
{
	return have ? reading.percent : 50;
}

static bool pm660_charging(void)
{
	return ready && pm660_chg_charging(pmic_read(CHGR_STATUS_1));
}

static bool pm660_cable(void)
{
	return ready ? cable : vbus_present();
}

static bool pm660_cable_irq(void)
{
	bool fired = vbus_irq();
	if (fired)
		pm660_poll();
	bool changed = cable != cable_told;
	cable_told = cable;
	return fired || changed;
}

static uint32_t pm660_mv(void)
{
	return have ? reading.mv : 0;
}

static int32_t pm660_ua(void)
{
	return have ? reading.ua : 0;
}

static uint32_t pm660_ua_age_ms(void)
{
	return have ? time_ms() - reading.t_ms : UINT32_MAX;
}

static const char *pm660_status(void)
{
	static char s[160];
	uint8_t icl = 0, fcc = 0, fv = 0;
	int t = reading.decidegrees;
	spmi_read(MISC_ICL_STATUS, &icl, 1);
	spmi_read(CHGR_FCC, &fcc, 1);
	spmi_read(CHGR_FV, &fv, 1);
	snprintf(s, sizeof s,
		 "usb %u, %s (%02x %02x), %u mA to %u mV, input %u mA; gauge %lu%% %lu mV %ld uA "
		 "%s C%s, %lu errors",
		 cable, pm660_chg_state(status1), status1, status2, pm660_fcc_ma(fcc),
		 pm660_fv_mv(fv), pm660_icl_ma(icl), reading.percent, reading.mv, reading.ua,
		 decidegrees_str(t), have ? "" : " (no reading)", errors);
	return s;
}

const struct battery_driver battery_pm660 = {
	.init = pm660_init,
	.poll = pm660_poll,
	.next_ms = pm660_next_ms,
	.percent = pm660_percent,
	.charging = pm660_charging,
	.cable = pm660_cable,
	.usb = pm660_cable,
	.cable_irq_init = vbus_irq_init,
	.cable_irq = pm660_cable_irq,
	.mv = pm660_mv,
	.ua = pm660_ua,
	.ua_age_ms = pm660_ua_age_ms,
	.status = pm660_status,
};
