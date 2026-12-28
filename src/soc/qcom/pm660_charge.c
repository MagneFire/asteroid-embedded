/* The gauge's scales are qpnp-fg-gen3's: 122.07 uV and 488.281 uA a step,
 * and the temperature in quarter kelvins, which OPPO's driver turns into
 * tenths of a degree. OPPO's driver also takes a monotonic SoC of 248 of
 * 255 as full. The charger's steps are qpnp-smb2's: 25 mA for the charge
 * current and the USB input limit, 7.5 mV from 3487.5 mV for the float
 * voltage. The temperature zones, with no hysteresis, are OPPO's for both
 * beluga cells. CC_SOC counts the nominal capacity in 2^30 - 1 steps. */
#include "pm660_charge.h"

#define FULL_RAW 248
#define CC_FULL  0x3fffffff

#define FCC_STEP_MA   25
#define FCC_MAX_CODE  180
#define FV_MIN_DMV    34875
#define FV_STEP_DMV   75
#define FV_MAX_CODE   191
#define ICL_STEP_MA   25
#define ICL_MAX_CODE  192
#define FLOAT_MV      4435
#define WARM_FLOAT_MV 4135

#define FG_THR_MIN_MV  2000
#define FG_THR_STEP_UV 15625

static const int16_t zone_top[PM660_ZONES] = { 0, 70, 120, 170, 413, 425, 430, 530 };
static const uint16_t zone_recharge_mv[PM660_ZONES] = { 4335, 4235, 4235, 4235,
							4335, 4335, 4335, 4035 };

uint32_t pm660_calc_fg_mv(uint8_t lsb, uint8_t msb)
{
	return (uint32_t)(((uint64_t)(msb << 8 | lsb) * 122070) / 1000000);
}

int32_t pm660_calc_fg_ua(uint8_t lsb, uint8_t msb)
{
	int16_t raw = (int16_t)(msb << 8 | lsb);
	return (int32_t)((int64_t)raw * 488281 / 1000);
}

int pm660_calc_fg_decidegrees(uint8_t lsb, uint8_t msb)
{
	int raw = (msb & 7) << 8 | lsb;
	return (raw * 250 - 273150) / 100;
}

int64_t pm660_calc_cc_nah(int32_t delta, uint16_t mah)
{
	return (int64_t)delta * mah * 1000000 / CC_FULL;
}

int32_t pm660_calc_cc_ua(int32_t delta, uint16_t mah, uint32_t elapsed_ms)
{
	if (!elapsed_ms)
		return 0;
	int64_t nah = -pm660_calc_cc_nah(delta, mah);
	return (int32_t)(nah / elapsed_ms * 3600 + nah % elapsed_ms * 3600 / elapsed_ms);
}

uint32_t pm660_calc_fg_percent(uint8_t raw)
{
	if (raw >= FULL_RAW)
		return 100;
	if (!raw)
		return 0;
	return ((uint32_t)(raw - 1) * 98 + (FULL_RAW - 2) / 2) / (FULL_RAW - 2) + 1;
}

void pm660_limits(const struct pm660_cell *cell, int decidegrees, struct pm660_limits *l)
{
	unsigned z = 1;
	while (z < PM660_ZONES && decidegrees > zone_top[z])
		z++;
	l->charge = decidegrees > zone_top[0] && z < PM660_ZONES;
	if (!l->charge)
		z = 0;
	l->charge_ma = cell->zone_ma[z] < cell->fcc_max_ma ? cell->zone_ma[z] : cell->fcc_max_ma;
	if (!l->charge_ma)
		l->charge = false;
	l->float_mv = z == PM660_ZONES - 1 ? WARM_FLOAT_MV : FLOAT_MV;
	l->recharge_mv = zone_recharge_mv[z];
}

uint8_t pm660_calc_fcc_code(uint16_t current_ma)
{
	unsigned code = current_ma / FCC_STEP_MA;
	return (uint8_t)(code > FCC_MAX_CODE ? FCC_MAX_CODE : code);
}

uint16_t pm660_calc_fcc_ma(uint8_t code)
{
	return (uint16_t)(code * FCC_STEP_MA);
}

uint8_t pm660_calc_fv_code(uint16_t voltage_mv)
{
	uint32_t dmv = voltage_mv * 10u;
	if (dmv < FV_MIN_DMV)
		return 0;
	unsigned c = (dmv - FV_MIN_DMV) / FV_STEP_DMV;
	return (uint8_t)(c > FV_MAX_CODE ? FV_MAX_CODE : c);
}

uint16_t pm660_calc_fv_mv(uint8_t code)
{
	return (uint16_t)((FV_MIN_DMV + code * FV_STEP_DMV) / 10);
}

uint8_t pm660_calc_fg_thr_code(uint16_t voltage_mv)
{
	if (voltage_mv < FG_THR_MIN_MV)
		return 0;
	unsigned code = (voltage_mv - FG_THR_MIN_MV) * 1000u / FG_THR_STEP_UV;
	return (uint8_t)(code > 0xff ? 0xff : code);
}

uint8_t pm660_calc_icl_code(uint16_t current_ma)
{
	unsigned code = current_ma / ICL_STEP_MA;
	return (uint8_t)(code > ICL_MAX_CODE ? ICL_MAX_CODE : code);
}

uint16_t pm660_calc_icl_ma(uint8_t code)
{
	return (uint16_t)(code * ICL_STEP_MA);
}

#define APSD_DCP_CDP_OCP 0x6e /* and QC 2.0/3.0, which OPPO keeps at 5 V */
#define APSD_FLOAT       0x10
#define SDP_MA           500
#define FLOAT_MA         1000

uint16_t pm660_calc_usb_icl_ma(const struct pm660_cell *cell, uint8_t apsd)
{
	if (apsd & APSD_DCP_CDP_OCP)
		return cell->icl_ma;
	if (apsd & APSD_FLOAT)
		return cell->icl_ma < FLOAT_MA ? cell->icl_ma : FLOAT_MA;
	return SDP_MA;
}

enum {
	TRICKLE,
	PRE,
	FAST,
	FULLON,
	TAPER,
	TERMINATE,
	INHIBIT,
	DISABLE,
};

bool pm660_chg_is_charging(uint8_t status1)
{
	return (status1 & 7) <= TAPER;
}

bool pm660_chg_is_done(uint8_t status1)
{
	return (status1 & 7) == TERMINATE;
}

const char *pm660_chg_state(uint8_t status1)
{
	static const char *const names[8] = { "trickle", "pre-charge", "fast",    "full-on",
					      "taper",   "done",       "inhibit", "disabled" };
	return names[status1 & 7];
}
