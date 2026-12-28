/* The register steps and the vendor's charging rules, as Huawei's driver
 * and device tree have them for sawfish. */
#include "mp2661.h"

#define VREG_MIN_MV  3600
#define VREG_MAX_MV  4545
#define VREG_STEP_MV 15
#define ICHG_MIN_MA  8
#define ICHG_MAX_MA  535
#define ICHG_STEP_MA 17

#define HYSTERESIS 30
#define DUE_DELTA  10

static const int zone_from[] = { 0, 100, 150, 200, 450 };
static const uint16_t zone_ma[] = { 0, 42, 127, 161, 450, 0 };

uint8_t mp2661_calc_vreg(unsigned voltage_mv)
{
	voltage_mv = voltage_mv < VREG_MIN_MV ? VREG_MIN_MV :
		     voltage_mv > VREG_MAX_MV ? VREG_MAX_MV :
						voltage_mv;
	return (uint8_t)((voltage_mv - VREG_MIN_MV) / VREG_STEP_MV << 2);
}

uint8_t mp2661_calc_ichg(unsigned current_ma)
{
	current_ma = current_ma < ICHG_MIN_MA ? ICHG_MIN_MA :
		     current_ma > ICHG_MAX_MA ? ICHG_MAX_MA :
						current_ma;
	return (uint8_t)((current_ma - ICHG_MIN_MA) / ICHG_STEP_MA);
}

unsigned mp2661_calc_ichg_ma(uint8_t code)
{
	return ICHG_MIN_MA + (code & MP2661_ICHG_MASK) * ICHG_STEP_MA;
}

int mp2661_calc_zone(int decidegrees, int zone)
{
	int hot = zone_from[4] - (zone == MP2661_HOT ? HYSTERESIS : 0);
	int cold = zone_from[0] + (zone == MP2661_COLD ? HYSTERESIS : 0);
	if (decidegrees >= hot)
		return MP2661_HOT;
	if (decidegrees >= zone_from[3])
		return MP2661_ZONE4;
	if (decidegrees >= zone_from[2])
		return MP2661_ZONE3;
	if (decidegrees >= zone_from[1])
		return MP2661_ZONE2;
	if (decidegrees >= cold)
		return MP2661_ZONE1;
	return MP2661_COLD;
}

bool mp2661_is_zone_due(int decidegrees, int last, int zone)
{
	int change = decidegrees - last;
	return zone == MP2661_ZONE_NONE || change >= DUE_DELTA || change <= -DUE_DELTA ||
	       (zone != MP2661_HOT && decidegrees >= zone_from[4]) ||
	       (zone != MP2661_COLD && decidegrees < zone_from[0]) ||
	       (zone == MP2661_HOT && decidegrees < zone_from[4] - HYSTERESIS) ||
	       (zone == MP2661_COLD && decidegrees >= zone_from[0] + HYSTERESIS);
}

unsigned mp2661_calc_zone_ma(int zone)
{
	return zone >= 0 && zone < (int)(sizeof zone_ma / sizeof zone_ma[0]) ? zone_ma[zone] : 0;
}

void mp2661_step(struct mp2661_step *s, int mv, int charge_ma, bool done, struct mp2661_target *t)
{
	t->restart = false;
	if (mv <= MP2661_STEP_MV - MP2661_STEP_DELTA_MV) {
		t->float_mv = MP2661_STEP_MV;
		t->ichg_ma = zone_ma[MP2661_ZONE4];
		s->count = 0;
		s->stepped = s->restarted = false;
	} else if (mv <= MP2661_STEP_MV) {
		if (!s->stepped) {
			t->float_mv = MP2661_STEP_MV;
			t->ichg_ma = zone_ma[MP2661_ZONE4];
			if (done) {
				s->count = 0;
				t->float_mv = MP2661_FULL_MV;
				t->ichg_ma = MP2661_STEP_MA;
				s->stepped = t->restart = true;
			} else if (charge_ma > MP2661_STEP_MA) {
				s->count = 0;
			} else if (++s->count == 3) {
				s->count = 0;
				if (mv > MP2661_STEP_MV - MP2661_STEP_DELTA_MV / 2) {
					t->float_mv = MP2661_FULL_MV;
					t->ichg_ma = MP2661_STEP_MA;
					s->stepped = true;
				}
			}
		}
		s->restarted = false;
	} else {
		t->float_mv = MP2661_FULL_MV;
		t->ichg_ma = charge_ma <= MP2661_CV_MA - MP2661_CV_DELTA_MA ? MP2661_CV_MA :
									      MP2661_STEP_MA;
		s->count = 0;
		s->stepped = false;
		if (!s->restarted)
			t->restart = s->restarted = true;
	}
}

bool mp2661_is_full(uint32_t voltage_mv, uint32_t percent)
{
	return voltage_mv >= MP2661_FULL_CHECK_MV && percent > MP2661_RECHARGE_PERCENT;
}
