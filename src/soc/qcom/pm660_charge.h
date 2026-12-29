/* The PM660's fuel gauge (FG Gen3) readings and its charger's (SMB2)
 * register codes, as the vendor's qpnp-fg-gen3 and qpnp-smb2 drivers have
 * them, and the charge limits by battery temperature and by what is on
 * the cable. No hardware involved. */
#ifndef PM660_CHARGE_H
#define PM660_CHARGE_H
#include <stdbool.h>
#include <stdint.h>

#define PM660_ZONES       8
#define PM660_PROFILE_LEN 224

/* How a watch's vendor limits charging. Zone 0 is everything up to its
 * top, too cold to charge; each later one ends at its own, and past the
 * last it is too hot. The input limits are for a computer's port, a
 * charger that leaves the data lines open and a cable not identified. */
struct pm660_policy {
	uint8_t zone_count;
	int16_t zone_top[PM660_ZONES]; /* tenths of a degree */
	uint16_t float_mv[PM660_ZONES], recharge_mv[PM660_ZONES];
	uint16_t computer_ma, float_charger_ma, unknown_ma;
};

/* A cell, as the vendor's tree gives it: the charge current for each of
 * the policy's zones (oppo,battery-current-coeffs), never more than
 * fcc_max_ma (qcom,fcc-max-ua), the thermistor coefficients the gauge
 * is given, and the gauge's profile (qcom,fg-profile-data) with the
 * thresholds qpnp-fg-gen3 sets beside it. icl_ma is the input limit from
 * a wall charger. */
struct pm660_cell {
	const char *name;
	const struct pm660_policy *policy;
	uint16_t mah, fcc_max_ma, icl_ma;
	uint16_t zone_ma[PM660_ZONES];
	uint8_t therm_coeffs[3];
	const uint8_t *profile;
	uint16_t cutoff_mv, empty_mv, float_mv, cc_cv_mv;
	int16_t sys_term_ma;
	uint8_t cutoff_ma, chg_term_ma, sync_sleep_ma;
};

/* What the charger is set to for a temperature: charging on or off, the
 * charge current, the float voltage and the voltage below which a
 * finished charge starts again. */
struct pm660_limits {
	bool charge;
	uint16_t charge_ma, float_mv, recharge_mv;
};

/* The gauge's registers, low byte first. */
uint32_t pm660_calc_fg_mv(uint8_t lsb, uint8_t msb);
/* Positive while discharging. */
int32_t pm660_calc_fg_ua(uint8_t lsb, uint8_t msb);
/* Tenths of a degree. */
int pm660_calc_fg_decidegrees(uint8_t lsb, uint8_t msb);
uint32_t pm660_calc_fg_percent(uint8_t raw);
/* The coulomb counter's change (CC_SOC, rising while charging) in nAh. */
int64_t pm660_calc_cc_nah(int32_t delta, uint16_t mah);
/* The average current, positive while discharging, over ms. */
int32_t pm660_calc_cc_ua(int32_t delta, uint16_t mah, uint32_t elapsed_ms);

void pm660_limits(const struct pm660_cell *cell, int decidegrees, struct pm660_limits *limits);

/* Register codes, rounded down so a limit is never exceeded, and back. */
uint8_t pm660_calc_fcc_code(uint16_t current_ma);
uint16_t pm660_calc_fcc_ma(uint8_t code);
uint8_t pm660_calc_fv_code(uint16_t voltage_mv);
uint16_t pm660_calc_fv_mv(uint8_t code);
uint8_t pm660_calc_icl_code(uint16_t current_ma);
uint16_t pm660_calc_icl_ma(uint8_t code);
/* A one-byte voltage threshold in the gauge's SRAM, truncated as
 * qpnp-fg-gen3's fg_encode_voltage does. */
uint8_t pm660_calc_fg_thr_code(uint16_t voltage_mv);
/* The input current limit for what APSD_RESULT_STATUS found on the cable. */
uint16_t pm660_calc_usb_icl_ma(const struct pm660_cell *cell, uint8_t apsd);

/* BATTERY_CHARGER_STATUS_1. */
bool pm660_chg_is_charging(uint8_t status1);
bool pm660_chg_is_done(uint8_t status1);
const char *pm660_chg_state(uint8_t status1);
#endif
