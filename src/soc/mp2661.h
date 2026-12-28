/* The MP2661 charger's registers and the vendor's charging rules for it,
 * no hardware involved. */
#ifndef MP2661_H
#define MP2661_H
#include <stdbool.h>
#include <stdint.h>

#define MP2661_INPUT    0x00
#define MP2661_POWER_ON 0x01
#define MP2661_ICHG     0x02
#define MP2661_DISCHG   0x03
#define MP2661_VREG     0x04
#define MP2661_TIMER    0x05
#define MP2661_MISC     0x06
#define MP2661_STATUS   0x07
#define MP2661_FAULT    0x08

#define MP2661_POWER_ON_CHG_OFF (1u << 3)
#define MP2661_STATUS_PG        (1u << 1)
#define MP2661_STATUS_CHG(v)    (((v) >> 3) & 3)
#define MP2661_FAULT_STMR       (1u << 2)
#define MP2661_ICHG_MASK        0x1f
#define MP2661_VREG_MASK        0xfc

enum {
	MP2661_NOT_CHARGING,
	MP2661_TRICKLE,
	MP2661_FAST,
	MP2661_DONE
};

/* The fields of the fixed registers, for a board's setup. */
#define MP2661_IN_HIZ     (1u << 7)
#define MP2661_IN_VIN(mv) ((((mv) - 3880) / 80) << 3)
/* 85 mA to 355 mA in 45 mA steps, then 455 mA. */
#define MP2661_IN_IIN(ma)      ((ma) >= 455 ? 7 : ((ma) - 85) / 45)
#define MP2661_UVLO(mv)        (((mv) - 2400) / 100)
#define MP2661_DISCHG_MA(ma)   ((((ma) - 200) / 200) << 3)
#define MP2661_PCB_OTP_OFF     (1u << 2)
#define MP2661_TRICKLE_MA(ma)  (((ma) - 6) / 7)
#define MP2661_VREG_TRICKLE_3V (1u << 1)
#define MP2661_VREG_RECHG_300  (1u << 0)
#define MP2661_TIMER_TERM      (1u << 6)
#define MP2661_TIMER_WDT(s)    (((s) / 40) << 4)
#define MP2661_TIMER_SAFETY    (1u << 3)
/* 3, 5, 8 or 12 hours. */
#define MP2661_TIMER_CC(h)     (((h) >= 12 ? 3 : (h) >= 8 ? 2 : (h) >= 5 ? 1 : 0) << 1)
#define MP2661_MISC_TMR2X      (1u << 6)
#define MP2661_MISC_BATFET_OFF (1u << 5)
#define MP2661_MISC_NTC        (1u << 3)
#define MP2661_MISC_THERMAL(c) (((c) - 60) / 20)

/* The vendor's limits: 4.395 V full, stepped down to 4.2 V and 280 mA
 * between 20 C and 45 C, recharging under 95 %. */
#define MP2661_FULL_MV          4395
#define MP2661_STEP_MV          4200
#define MP2661_STEP_DELTA_MV    200
#define MP2661_STEP_MA          280
#define MP2661_CV_MA            263
#define MP2661_CV_DELTA_MA      170
#define MP2661_FULL_CHECK_MV    4350
#define MP2661_RECHARGE_PERCENT 95
#define MP2661_CLEAR_PERCENT    90
#define MP2661_RESTART_MS       200

/* The cell's temperature bands the charge current goes by. */
enum {
	MP2661_COLD,
	MP2661_ZONE1,
	MP2661_ZONE2,
	MP2661_ZONE3,
	MP2661_ZONE4,
	MP2661_HOT,
	MP2661_ZONE_NONE
};

/* The register codes for a float voltage and a charge current, clamped
 * to the chip's range. */
uint8_t mp2661_calc_vreg(unsigned voltage_mv);
uint8_t mp2661_calc_ichg(unsigned current_ma);
unsigned mp2661_calc_ichg_ma(uint8_t code);

/* The band for a temperature, with 3 C to leave hot or cold. */
int mp2661_calc_zone(int decidegrees, int zone);
/* Whether the band is looked at again: on a change of 1 C since the last
 * look, or once hot or cold can be left. */
bool mp2661_is_zone_due(int decidegrees, int last, int zone);
/* The band's charge current, 0 for no charging. */
unsigned mp2661_calc_zone_ma(int zone);

/* The step charging between 20 C and 45 C with a cable in, once a look:
 * from the cell's voltage and the current going in, what to set and
 * whether charging is switched off and on again for it. */
struct mp2661_step {
	unsigned count;
	bool stepped, restarted;
};

struct mp2661_target {
	unsigned float_mv, ichg_ma;
	bool restart;
};

void mp2661_step(struct mp2661_step *step, int voltage_mv, int charge_ma, bool done,
		 struct mp2661_target *target);

/* A charge the chip ended counts as full from this voltage and level. */
bool mp2661_is_full(uint32_t voltage_mv, uint32_t percent);
#endif
