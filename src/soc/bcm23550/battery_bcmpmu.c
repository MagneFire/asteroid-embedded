/* The two tetra cells share the BCM59054 charger, thermistor and gauge. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "display/display.h"

#define CELL_ID_GPIO      22
#define EMPTY_MV          3400
#define MAX_CELL_MV       4375
#define LOW_TEMP          51
#define WARM_TEMP         430
#define HIGH_TEMP         550
#define TEMP_HYST         30
#define SHUTDOWN_TEMP     680
#define DIE_SHUTDOWN_TEMP 1300
#define EOC_MV            4315
#define RECHARGE_GAP_MV   100
#define CABLE_POLL_MS     1000
#define LOW_POLL_MS       5000
#define LOW_POLL_BELOW_MV 3600
#define BATTERY_POLL_MS   60000
/* The vendor's five-reading window and its count of readings at a
 * cutoff before the percentage follows. */
#define VBAT_WINDOW     5
#define CUTOFF_READINGS 4

#define FG_EOC_CNT_THRLD        5
#define CHARG_ALGO_POLL_TIME_MS 30000

#define MBCCTRL1              0x40
#define MBCCTRL2              0x41
#define MBCCTRL3              0x42
#define MBCCTRL5              0x44
#define MBCCTRL7              0x46
#define MBCCTRL9              0x48
#define MBCCTRL10             0x49
#define MBCCTRL1_TCH_2_0_MASK 0x38
#define MBCCTRL2_SW_TMR_EN    BIT(2)
#define MBCCTRL3_USB_HOSTEN   BIT(0)
#define MBCCTRL3_HW_MC_ST_EN  BIT(1)
#define MBCCTRL3_SWUP         BIT(2)
#define CHARGE_CONTROL_MASK   (MBCCTRL3_SWUP | MBCCTRL3_HW_MC_ST_EN | MBCCTRL3_USB_HOSTEN)
#define MBCCTRL5_BC12_EN      BIT(0)
#define MBCCTRL9_EOC_DET_MODE BIT(0)
#define MBCCTRL9_SW_EOC       BIT(1)
#define CURRENT_265_MA        1
#define CURRENT_497_MA        3
#define FLOAT_NORMAL          0x14

#define INT1_UNPLUG       BIT(1)
#define INT1_BAT_REMOVE   BIT(3)
#define INT2_FAULTS       (BIT(0) | BIT(1) | BIT(2) | BIT(3) | BIT(4) | BIT(7))
#define INT3_TIMERS       (BIT(0) | BIT(1) | BIT(2))
#define INT4_VBUS_INVALID BIT(0)

#define ENV_BASE               0xe9
#define ENV1_BAT_OV            BIT(4)
#define ENV2_USB_VALID         BIT(7)
#define ENV2_USB_OV            BIT(6)
#define ENV2_USB_PORT_DISABLED BIT(4)
#define ENV2_UBPD_INT          BIT(2)
#define ENV2_CHARGER_PRESENT   BIT(0)
#define ENV3_FOLDBACK          BIT(0)
#define ENV4_VBUS              BIT(0)
#define ENV5_BAT_PRESENT       BIT(0)
#define ENV5_THERMAL_FAULT     (BIT(1) | BIT(2) | BIT(5))
#define ENV6_CHARGE_ERROR      BIT(0)
#define ENV6_TIMER_EXPIRED     (BIT(5) | BIT(7))

#define FG_CTRL1          0xa0
#define FG_CTRL2          0xa1
#define FG_OPMODE         0xa2
#define FG_OPMODE_STATES  0x0f
#define FG_STOP_IN_STATE0 BIT(0)
#define FG_RATE           0xa3
#define FG_ACCUMULATOR    0xa6
#define FG_CURRENT_SAMPLE 0xb0
#define FG_OFFSET         0xb4
#define FG_HOST_ENABLE    BIT(0)
#define FG_SYNC           BIT(6)
#define FG_FAST_CAL       BIT(1)
#define FG_RESET          BIT(4)
#define FG_FREEZE_READ    BIT(5)
#define FG_FREEZE_SAMPLE  BIT(6)
#define FG_VALID          BIT(7)
#define FG_SCALE          679
#define FG_MILLIHZ        4083
#define FG_SLEEP_MILLIHZ  32000 /* the sleep counter runs at 32 Hz */
#define FG_CAL_MS         500
/* The first current sample after a calibration is far off. */
#define FG_SETTLE_MS 300
/* The vendor's guess for the time the gauge stops, by screen. */
#define SLEEP_UA_BLANK 1450
#define SLEEP_UA_LIT   4500

/* From Sony's brooks cell data. Temperatures are in tenths of a degree. */
static const struct {
	uint16_t raw;
	int16_t temp;
} ntc[] = {
	{ 34, 800 },   { 40, 750 },   { 47, 700 },  { 56, 650 },   { 66, 600 },   { 79, 550 },
	{ 82, 540 },   { 85, 530 },   { 88, 520 },  { 94, 500 },   { 113, 450 },  { 117, 440 },
	{ 121, 430 },  { 126, 420 },  { 135, 400 }, { 162, 350 },  { 193, 300 },  { 230, 250 },
	{ 273, 200 },  { 292, 180 },  { 302, 170 }, { 312, 160 },  { 323, 150 },  { 333, 140 },
	{ 344, 130 },  { 355, 120 },  { 378, 100 }, { 401, 80 },   { 413, 70 },   { 425, 60 },
	{ 438, 50 },   { 502, 0 },    { 568, -50 }, { 634, -100 }, { 698, -150 }, { 758, -200 },
	{ 812, -250 }, { 858, -300 },
};

static const uint8_t ocv_percent[] = {
	0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 15, 20, 25,  30,
	35, 40, 45, 50, 55, 60, 65, 70, 75, 80, 85, 90, 95, 100,
};

static const struct cell {
	uint16_t capacity_mah;
	uint16_t cutoff_1, cutoff_2;
	uint16_t warm_eoc_mv, warm_eoc_ma;
	int normal_temp;
	uint8_t warm_float;
	uint16_t ocv[ARRAY_SIZE(ocv_percent)];
} cells[] = {
	{
		.capacity_mah = 390,
		.cutoff_1 = 3452,
		.cutoff_2 = 3501,
		.warm_eoc_mv = 4165,
		.warm_eoc_ma = 390 / 20,
		.normal_temp = 121,
		.warm_float = 0x0e,
		.ocv = { EMPTY_MV, 3595, 3627, 3650, 3664, 3678, 3681, 3683, 3686, 3688,
			 3690,     3720, 3743, 3767, 3789, 3806, 3824, 3846, 3872, 3906,
			 3952,     3997, 4039, 4084, 4132, 4182, 4234, 4287, 4331 },
	},
	{
		.capacity_mah = 420,
		.cutoff_1 = 3413,
		.cutoff_2 = 3478,
		.warm_eoc_mv = 4043,
		.warm_eoc_ma = UINT16_MAX, /* no CV phase */
		.normal_temp = 171,
		.warm_float = 0x09,
		.ocv = { EMPTY_MV, 3498, 3548, 3598, 3635, 3659, 3683, 3687, 3690, 3692,
			 3694,     3710, 3743, 3766, 3788, 3803, 3821, 3841, 3867, 3902,
			 3946,     3979, 4027, 4082, 4124, 4172, 4221, 4273, 4329 },
	},
};

enum zone {
	ZONE_COLD,
	ZONE_COOL,
	ZONE_NORMAL,
	ZONE_WARM,
	ZONE_HOT,
};

enum env_index {
	ENV1,
	ENV2,
	ENV3,
	ENV4,
	ENV5,
	ENV6,
	ENV_COUNT
};

static const struct cell *cell;
static bool pmu_ready, limits_ready, gauge_ready, force_poll, polled;
static bool charging, must_stop, full, present, present_known, emergency, timed_out;
static bool have_current, have_charge, algo_ran;
static unsigned eoc_cnt;
static enum zone zone;
static uint8_t active_current, active_float;
static uint32_t poll_at, current_at, algo_at, battery_mv, filtered_mv, vfloat_eoc;
static uint16_t vbat[VBAT_WINDOW];
static unsigned vbat_next;
static bool vbat_primed;
static uint32_t cutoff_cap = 100, cutoff_run_cap;
static unsigned cutoff_run;
static int32_t eoc_ua;
static int32_t battery_ua, average_ua, sleep_ua = SLEEP_UA_LIT, sleep_ua_next = SLEEP_UA_LIT;
static int64_t charge_uas;
static const char *status = "starting";

static bool verify(uint8_t map, uint8_t reg, uint8_t mask, uint8_t val)
{
	uint8_t actual;
	return !bcmpmu_read(map, reg, &actual) && (actual & mask) == val;
}

static bool set_checked(uint8_t map, uint8_t reg, uint8_t mask, uint8_t val)
{
	/* Locked limits can reject a write. Their readback decides. */
	bcmpmu_update(map, reg, mask, val);
	return verify(map, reg, mask, val);
}

static bool charge_switch(bool enable)
{
	return set_checked(0, MBCCTRL3, CHARGE_CONTROL_MASK,
			   MBCCTRL3_SWUP | (enable ? MBCCTRL3_USB_HOSTEN : 0));
}

static void stop_charge(void)
{
	charging = false;
	must_stop = !charge_switch(false);
}

static bool configure_charge(void)
{
	static const struct {
		uint8_t map, reg, mask, val;
	} limits[] = {
		{ 0, 0x45, 0x3f, 0x34 },
		{ 0, 0x47, 0x1f, 0x18 },
		{ 0, 0x4a, 0x0f, 0x0f },
		{ 1, 0xca, 0xe0, 0xc0 },
		{ 1, 0xcc, 0xff, 0x4f },
		{ 1, 0xcd, 0xff, 0x58 },
		{ 1, 0xce, 0xff, 0xb6 },
		{ 1, 0xcf, 0xff, 0x91 },
		{ 1, 0xd0, 0xff, 0x05 },
		{ 1, 0xd3, 0xff, 0x18 },
		{ 1, 0xd5, 0xff, 0x12 },
		{ 1, 0xd6, 0xff, 0x00 },
		{ 1, 0xd7, 0xff, 0x12 },
		{ 1, 0xd8, 0x7f, 0x40 },
		{ 1, 0xbf, 0xff, 0x64 },
		{ 1, 0x40, 0x04, 0x00 },
		{ 1, 0x4e, 0x10, 0x00 },
		{ 0, MBCCTRL1, MBCCTRL1_TCH_2_0_MASK, MBCCTRL1_TCH_2_0_MASK },
		{ 0, MBCCTRL2, MBCCTRL2_SW_TMR_EN, 0 },
		{ 0, MBCCTRL5, MBCCTRL5_BC12_EN, MBCCTRL5_BC12_EN },
		{ 0, MBCCTRL9, MBCCTRL9_EOC_DET_MODE | MBCCTRL9_SW_EOC, MBCCTRL9_EOC_DET_MODE },
		{ 0, MBCCTRL7, 0x1f, FLOAT_NORMAL },
		{ 0, MBCCTRL10, 0x0f, CURRENT_265_MA },
	};

	stop_charge();
	if (must_stop)
		return false;
	bool ok = true;
	for (unsigned i = 0; i < ARRAY_SIZE(limits); i++) {
		if (!set_checked(limits[i].map, limits[i].reg, limits[i].mask, limits[i].val)) {
			log_printf("battery: limit M%u:%02x did not verify\n", limits[i].map,
				   limits[i].reg);
			ok = false;
		}
	}
	return ok;
}

/* The calibration bit is written back as read, as the vendor does, so a
 * strobe does not cut a running calibration short. */
static int fg_strobe(uint8_t bits)
{
	uint8_t control;
	int ret = bcmpmu_read(1, FG_CTRL2, &control);
	if (ret)
		return ret;
	control &= ~(FG_RESET | FG_FREEZE_READ | FG_FREEZE_SAMPLE);
	return bcmpmu_write(1, FG_CTRL2, control | bits);
}

static bool gauge_read(uint8_t reg, uint8_t *data, unsigned count)
{
	for (unsigned i = 0; i < count; i++)
		if (bcmpmu_read(1, reg + i, &data[i]))
			return false;
	return true;
}

static bool gauge_offset(int16_t *offset)
{
	uint8_t b[2];
	if (!gauge_read(FG_OFFSET, b, ARRAY_SIZE(b)))
		return false;
	*offset = (int16_t)(b[0] << 8 | b[1]);
	return true;
}

static bool cal_pending, cal_had_offset, cal_settling;
static int16_t cal_before;
static uint32_t cal_at, cal_done_at;

static bool gauge_start_cal(uint32_t now)
{
	if (cal_pending && now - cal_at < FG_CAL_MS)
		return true;
	uint8_t control;
	if (bcmpmu_read(1, FG_CTRL2, &control))
		return false;
	control &= ~(FG_RESET | FG_FREEZE_READ | FG_FREEZE_SAMPLE);
	/* Whether the bit clears by itself is not known; a bit left set gives no edge. */
	if ((control & FG_FAST_CAL) && bcmpmu_write(1, FG_CTRL2, control & ~FG_FAST_CAL))
		return false;
	cal_had_offset = gauge_offset(&cal_before);
	if (bcmpmu_write(1, FG_CTRL2, control | FG_FAST_CAL))
		return false;
	cal_pending = true;
	cal_at = now;
	return true;
}

static void gauge_finish_cal(uint32_t now, say_fn say)
{
	cal_pending = false;
	cal_settling = true;
	cal_done_at = now;
	int16_t after;
	uint8_t control;
	if (!cal_had_offset || !gauge_offset(&after) || bcmpmu_read(1, FG_CTRL2, &control)) {
		log_printf("battery: gauge calibrated, offset not read\n");
		if (say)
			say("gauge: calibrated, offset not read\n");
		return;
	}
	log_printf("battery: gauge offset %d before calibration, %d after (a1 %02x)\n", cal_before,
		   after, control);
	if (say)
		say("gauge: offset %d before calibration, %d after %d ms (a1 %02x)\n", cal_before,
		    after, FG_CAL_MS, control);
}

/* The vendor resets after its calibration at boot, which has left the
 * offset at 0 here. */
static bool gauge_init(void)
{
	return !bcmpmu_update(1, FG_OPMODE, FG_OPMODE_STATES, FG_STOP_IN_STATE0) &&
	       !bcmpmu_update(1, FG_RATE, 3, 1) && /* 4 Hz */
	       !bcmpmu_update(1, FG_CTRL1, FG_SYNC | FG_HOST_ENABLE, FG_SYNC | FG_HOST_ENABLE) &&
	       !fg_strobe(FG_RESET) && gauge_start_cal(time_ms());
}

static bool gauge_settling(uint32_t now)
{
	if (cal_settling && now - cal_done_at >= FG_SETTLE_MS)
		cal_settling = false;
	return cal_pending || cal_settling;
}

static int64_t full_charge_uas(void)
{
	return (int64_t)cell->capacity_mah * 3600000;
}

static int64_t ocv_charge(uint32_t mv)
{
	if (mv <= EMPTY_MV)
		return 0;
	int64_t capacity = full_charge_uas();
	for (unsigned i = 1; i < ARRAY_SIZE(ocv_percent); i++) {
		if (mv < cell->ocv[i]) {
			unsigned span = cell->ocv[i] - cell->ocv[i - 1];
			unsigned base = ocv_percent[i - 1];
			unsigned rise = ocv_percent[i] - base;
			return capacity * (base * span + (mv - cell->ocv[i - 1]) * rise) /
			       (100 * span);
		}
	}
	return capacity;
}

static int64_t gauge_uas;
static uint32_t gauge_counted_ms, gauge_sleep_ms;

/* Takes the coulomb counter's charge since its last latch into the
 * totals. */
static bool gauge_latch(void)
{
	uint8_t counter[8];
	if (fg_strobe(FG_FREEZE_READ) ||
	    !gauge_read(FG_ACCUMULATOR, counter, ARRAY_SIZE(counter)) || !(counter[0] & FG_VALID))
		return false;
	uint32_t raw = ((counter[0] & 3u) << 24) | ((uint32_t)counter[1] << 16) |
		       ((uint32_t)counter[2] << 8) | counter[3];
	int32_t accum = (int32_t)(raw ^ BIT(25)) - (int32_t)BIT(25);
	unsigned active = ((counter[4] & 0x0fu) << 8) | counter[5];
	unsigned sleep = ((unsigned)counter[6] << 8) | counter[7];
	/* The latch gives the charge since the preceding snapshot. */
	int64_t delta = (int64_t)accum * FG_SCALE * 1000 / FG_MILLIHZ -
			(int64_t)sleep * sleep_ua * 1000 / FG_SLEEP_MILLIHZ;
	uint32_t sleep_ms = (uint32_t)((uint64_t)sleep * 1000000u / FG_SLEEP_MILLIHZ);
	uint32_t elapsed = active * 1000000u / FG_MILLIHZ + sleep_ms;
	sleep_ua = sleep_ua_next;
	gauge_uas += (int64_t)accum * FG_SCALE * 1000 / FG_MILLIHZ;
	gauge_counted_ms += active * 1000000u / FG_MILLIHZ;
	gauge_sleep_ms += sleep_ms;
	if (!elapsed)
		return false;
	average_ua = (int32_t)(delta * 1000 / elapsed);
	if (have_charge)
		charge_uas += delta;
	return true;
}

static bool measure_charge(bool voltage_valid, uint32_t now)
{
	bool counted = false, sample_valid = false;
	if (gauge_ready) {
		uint8_t sample[2];
		if (!gauge_settling(now) && !fg_strobe(FG_FREEZE_SAMPLE) &&
		    gauge_read(FG_CURRENT_SAMPLE, sample, ARRAY_SIZE(sample))) {
			int32_t raw = (int16_t)((sample[0] << 8) | sample[1]);
			battery_ua = (raw + (raw > 0 ? 2 : -2)) / 4 * FG_SCALE;
			have_current = true;
			current_at = now;
			average_ua = battery_ua;
			sample_valid = true;
		}
		counted = gauge_latch();
	}
	if (voltage_valid && (!have_charge || !counted)) {
		charge_uas = ocv_charge(filtered_mv);
		have_charge = true;
	}
	int64_t capacity = full_charge_uas();
	if (charge_uas > capacity)
		charge_uas = capacity;
	if (charge_uas < 0)
		charge_uas = 0;
	return sample_valid;
}

/* The middle three of the window, as the vendor's interquartile mean. */
static uint32_t vbat_filter(uint32_t mv)
{
	if (!vbat_primed) {
		for (unsigned i = 0; i < VBAT_WINDOW; i++)
			vbat[i] = (uint16_t)mv;
		vbat_primed = true;
	}
	vbat[vbat_next] = (uint16_t)mv;
	vbat_next = (vbat_next + 1) % VBAT_WINDOW;
	uint16_t v[VBAT_WINDOW];
	memcpy(v, vbat, sizeof v);
	for (unsigned i = 1; i < VBAT_WINDOW; i++)
		for (unsigned j = i; j && v[j - 1] > v[j]; j--) {
			uint16_t t = v[j];
			v[j] = v[j - 1];
			v[j - 1] = t;
		}
	uint32_t sum = 0;
	for (unsigned i = VBAT_WINDOW / 4; i < VBAT_WINDOW - VBAT_WINDOW / 4; i++)
		sum += v[i];
	return sum / (VBAT_WINDOW - 2 * (VBAT_WINDOW / 4));
}

static uint32_t load_cap(uint32_t mv)
{
	return mv <= EMPTY_MV ? 0 : mv <= cell->cutoff_1 ? 1 : mv <= cell->cutoff_2 ? 2 : 100;
}

/* A cap takes CUTOFF_READINGS filtered readings below the one in force,
 * and then the mildest of them; it holds until a cable comes. */
static void cutoff_update(uint32_t mv)
{
	uint32_t cap = load_cap(mv);
	if (cap >= cutoff_cap) {
		cutoff_run = 0;
		return;
	}
	if (!cutoff_run || cap > cutoff_run_cap)
		cutoff_run_cap = cap;
	if (++cutoff_run >= CUTOFF_READINGS) {
		cutoff_cap = cutoff_run_cap;
		cutoff_run = 0;
	}
}

static void cutoff_reset(void)
{
	cutoff_cap = 100;
	cutoff_run = 0;
}

static bool thermistor_temp(uint16_t raw, int *temp)
{
	if (raw < ntc[0].raw)
		return false;
	for (unsigned i = 1; i < ARRAY_SIZE(ntc); i++) {
		if (raw <= ntc[i].raw) {
			int span = ntc[i].raw - ntc[i - 1].raw;
			int rise = ntc[i].temp - ntc[i - 1].temp;
			*temp = ntc[i - 1].temp + (raw - ntc[i - 1].raw) * rise / span;
			return true;
		}
	}
	return false;
}

static enum zone temperature_zone(int temp, enum zone prev)
{
	int cold = cell == &cells[0] ? cell->normal_temp : LOW_TEMP + 1;
	if (temp < cold || (prev == ZONE_COLD && temp < cold + TEMP_HYST))
		return ZONE_COLD;
	if (temp >= HIGH_TEMP || (prev == ZONE_HOT && temp >= HIGH_TEMP - TEMP_HYST))
		return ZONE_HOT;
	if (temp > WARM_TEMP || (prev == ZONE_WARM && temp > WARM_TEMP - TEMP_HYST))
		return ZONE_WARM;
	if (temp < cell->normal_temp || (prev == ZONE_COOL && temp < cell->normal_temp + TEMP_HYST))
		return ZONE_COOL;
	return ZONE_NORMAL;
}

static bool set_sw_eoc(bool eoc)
{
	return set_checked(0, MBCCTRL9, MBCCTRL9_EOC_DET_MODE | MBCCTRL9_SW_EOC,
			   MBCCTRL9_EOC_DET_MODE | (eoc ? MBCCTRL9_SW_EOC : 0));
}

static bool charge_at_limits(uint8_t current, uint8_t vfloat)
{
	if (!charging || current != active_current || vfloat != active_float) {
		stop_charge();
		if (must_stop || !set_sw_eoc(false) || !set_checked(0, MBCCTRL7, 0x1f, vfloat) ||
		    !set_checked(0, MBCCTRL10, 0x0f, current) || !charge_switch(true)) {
			stop_charge();
			return false;
		}
		active_current = current;
		active_float = vfloat;
		charging = true;
		return true;
	}
	if (verify(0, MBCCTRL3, CHARGE_CONTROL_MASK, MBCCTRL3_SWUP | MBCCTRL3_USB_HOSTEN))
		return true;
	stop_charge();
	return false;
}

static bool charger_status(uint8_t *env)
{
	for (unsigned i = 0; i < ENV_COUNT; i++)
		if (bcmpmu_read(0, ENV_BASE + i, &env[i]))
			return false;
	return true;
}

static bool charger_fault(const uint8_t *env)
{
	/* ENV2_USB_VALID only goes high after MBCCTRL3_USB_HOSTEN turns the charger on. */
	return (env[ENV1] & ENV1_BAT_OV) ||
	       (env[ENV2] & (ENV2_CHARGER_PRESENT | ENV2_UBPD_INT)) !=
		       (ENV2_CHARGER_PRESENT | ENV2_UBPD_INT) ||
	       (env[ENV2] & (ENV2_USB_OV | ENV2_USB_PORT_DISABLED)) ||
	       (env[ENV3] & ENV3_FOLDBACK) ||
	       (env[ENV5] & (ENV5_BAT_PRESENT | ENV5_THERMAL_FAULT)) != ENV5_BAT_PRESENT ||
	       (env[ENV6] & (ENV6_CHARGE_ERROR | ENV6_TIMER_EXPIRED));
}

static void reset_session(void)
{
	timed_out = false;
	full = false;
	eoc_cnt = 0;
	algo_ran = false;
}

static void charger_irq(uint8_t int1, uint8_t int2, uint8_t int3, uint8_t int4)
{
	/* IRQ status is drained in the main loop, where it is safe to use I2C. */
	if (int1 & INT1_UNPLUG)
		reset_session();
	else if (int3 & INT3_TIMERS)
		timed_out = true;
	if ((int1 & (INT1_UNPLUG | INT1_BAT_REMOVE)) || (int2 & INT2_FAULTS) ||
	    (int3 & INT3_TIMERS) || (int4 & INT4_VBUS_INVALID))
		stop_charge();
	force_poll = true;
}

static const char *sw_maint_charging(void)
{
	if (full) {
		if (battery_mv >= vfloat_eoc - RECHARGE_GAP_MV)
			return "full";
		if (!set_sw_eoc(false))
			return "recharge setup failed";
		full = false;
		return NULL;
	}

	uint32_t mv = zone == ZONE_WARM ? cell->warm_eoc_mv : EOC_MV;
	int32_t ua = (zone == ZONE_WARM ? cell->warm_eoc_ma : cell->capacity_mah / 20) * 1000;
	if (mv != vfloat_eoc || ua != eoc_ua) {
		vfloat_eoc = mv;
		eoc_ua = ua;
		eoc_cnt = 0;
	}
	if (battery_mv >= vfloat_eoc && battery_ua > 0 && battery_ua <= eoc_ua &&
	    eoc_cnt++ > FG_EOC_CNT_THRLD) {
		eoc_cnt = 0;
		if (!set_sw_eoc(true))
			return "end of charge setup failed";
		full = true;
		log_printf("battery: full at %lu mV, recharge below %lu mV\n",
			   (unsigned long)battery_mv,
			   (unsigned long)(vfloat_eoc - RECHARGE_GAP_MV));
		charge_uas = full_charge_uas();
		stop_charge();
		return "full";
	}
	if (eoc_cnt && (battery_mv < vfloat_eoc || battery_ua > eoc_ua))
		eoc_cnt = 0;
	return NULL;
}

static const char *charge_policy(uint32_t now, bool valid, bool fault)
{
	if (!present)
		return "unplugged";
	if (!limits_ready || must_stop)
		return "charger setup failed";
	if (timed_out)
		return "charge timer expired";
	if (!valid)
		return "battery reading invalid";
	if (fault)
		return "PMU charge fault";
	if (zone == ZONE_HOT || zone == ZONE_COLD)
		return "battery outside charge temperature";
	if (!algo_ran || now - algo_at >= CHARG_ALGO_POLL_TIME_MS) {
		algo_ran = true;
		algo_at = now;
		const char *stop = sw_maint_charging();
		if (stop)
			return stop;
	} else if (full) {
		return "full";
	}

	uint8_t current = zone == ZONE_NORMAL ? CURRENT_497_MA : CURRENT_265_MA;
	uint8_t vfloat = zone == ZONE_WARM ? cell->warm_float : FLOAT_NORMAL;
	if (!charge_at_limits(current, vfloat))
		return "charge settings failed";
	return NULL;
}

static uint32_t poll_period(void)
{
	if (bcmpmu_is_vbus_present() || present || must_stop || emergency)
		return CABLE_POLL_MS;
	return filtered_mv && filtered_mv < LOW_POLL_BELOW_MV ? LOW_POLL_MS : BATTERY_POLL_MS;
}

static void battery_poll(void)
{
	if (!pmu_ready)
		return;
	uint32_t now = time_ms();
	if (cal_pending && now - cal_at >= FG_CAL_MS)
		gauge_finish_cal(now, NULL);
	if (polled && !force_poll && now - poll_at < poll_period())
		return;
	force_poll = false;
	polled = true;
	poll_at = now;
	bcmpmu_poll_irqs();

	uint8_t env[ENV_COUNT] = { 0 };
	bool live = charger_status(env);
	if (live) {
		bool was_present = present;
		present = (env[ENV4] & ENV4_VBUS) || (env[ENV2] & ENV2_CHARGER_PRESENT);
		if (was_present && !present)
			reset_session();
		if (present != was_present)
			vbat_primed = false;
		if (present)
			cutoff_reset();
		if (present_known && present != was_present && gauge_ready && !gauge_start_cal(now))
			log_printf("battery: gauge calibration not started\n");
		present_known = true;
		if (present && (env[ENV6] & ENV6_TIMER_EXPIRED))
			timed_out = true;
	}

	uint16_t raw;
	uint32_t mv = 0;
	int temp = 0, die = 0;
	bool voltage_valid = !bcmpmu_adc_read(0, &raw);
	if (voltage_valid) {
		mv = (uint32_t)raw * 4800 / 1024;
		voltage_valid = mv != 0;
		if (voltage_valid) {
			battery_mv = mv;
			filtered_mv = vbat_filter(mv);
			if (live && !present)
				cutoff_update(filtered_mv);
		}
	}
	bool die_valid = !bcmpmu_adc_read(14, &raw);
	if (die_valid)
		die = ((int)raw * 514 - 284000) / 100;
	bool temp_ok = !bcmpmu_adc_read(5, &raw);
	bool overhot = temp_ok && raw < ntc[0].raw;
	bool temp_valid = temp_ok && thermistor_temp(raw, &temp);
	if (overhot)
		temp = ntc[0].temp;
	if (overhot || (temp_valid && temp >= SHUTDOWN_TEMP) ||
	    (die_valid && die >= DIE_SHUTDOWN_TEMP)) {
		if (!emergency)
			log_printf("battery: thermal shutdown, cell %d and die %d tenths C\n", temp,
				   die);
		emergency = true;
	}
	if (emergency) {
		status = "thermal shutdown";
		stop_charge();
		power_off_arm();
		reboot();
	}

	bool recent_current = have_current && now - current_at < 250;
	bool fresh_current = !recent_current && measure_charge(voltage_valid, now);
	if (temp_valid)
		zone = temperature_zone(temp, zone);
	bool valid = live && voltage_valid && mv <= MAX_CELL_MV && die_valid && temp_valid &&
		     (recent_current || fresh_current || gauge_settling(now));
	const char *blocked = charge_policy(now, valid, !live || charger_fault(env));
	if (blocked && (charging || must_stop))
		stop_charge();
	const char *next_status = blocked ? blocked : "charging";
	if (next_status != status) {
		status = next_status;
		log_printf("battery: %s (%lu mV, cell %d/%u, die %d/%u, env %02x %02x %02x %02x "
			   "%02x %02x)\n",
			   status, (unsigned long)mv, temp, (unsigned)temp_valid, die,
			   (unsigned)die_valid, env[0], env[1], env[2], env[3], env[4], env[5]);
	}
}

static void battery_init(void)
{
	uint8_t id;
	pmu_ready = !bcmpmu_read(0, 0x1e, &id) && id == 0x54;
	if (!pmu_ready) {
		status = "PMU unavailable";
		return;
	}
	limits_ready = configure_charge();
	gpio_config(CELL_ID_GPIO, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	unsigned variant = gpio_get(CELL_ID_GPIO) != 0;
	cell = &cells[variant];
	log_printf("battery: Sony_%u, %u mAh, charge limits %s\n", variant, cell->capacity_mah,
		   limits_ready ? "verified" : "failed");
	gauge_ready = gauge_init();
	if (!gauge_ready)
		log_printf("battery: coulomb counter setup failed\n");
	zone = ZONE_NORMAL;
}

static void cable_irq_init(void)
{
	if (!pmu_ready)
		return;
	bcmpmu_set_charger_cb(charger_irq);
	bcmpmu_vbus_irq_init();
	if (bcmpmu_update(0, 0x30, INT1_BAT_REMOVE, 0) || bcmpmu_update(0, 0x31, INT2_FAULTS, 0) ||
	    bcmpmu_update(0, 0x32, INT3_TIMERS, 0) || bcmpmu_update(0, 0x37, BIT(6), 0) ||
	    bcmpmu_update(0, 0x39, BIT(7), 0))
		log_printf("battery: charge IRQ setup failed\n");
}

/* Waking, the switch waits for the next latch, to keep the PMU traffic
 * out of the wake. */
static void battery_asleep(bool on)
{
	if (on) {
		if (pmu_ready && gauge_ready)
			gauge_latch();
		sleep_ua = sleep_ua_next = display_is_showing() ? SLEEP_UA_LIT : SLEEP_UA_BLANK;
	} else {
		sleep_ua_next = SLEEP_UA_LIT;
	}
}

static void gauge_calibrate(say_fn say)
{
	cal_pending = false;
	if (!gauge_start_cal(time_ms())) {
		say("gauge: calibration not started\n");
		return;
	}
	delay_ms(FG_CAL_MS);
	gauge_finish_cal(time_ms(), say);
}

void bcmpmu_gauge_command(const char *args, say_fn say)
{
	if (!pmu_ready || !gauge_ready) {
		say("gauge: not set up\n");
		return;
	}
	if (!strcmp(args, "cal")) {
		gauge_calibrate(say);
		return;
	}
	if (!strcmp(args, "keep on") || !strcmp(args, "keep off")) {
		bool keep = !strcmp(args, "keep on");
		if (bcmpmu_update(1, FG_OPMODE, FG_OPMODE_STATES, keep ? 0 : FG_STOP_IN_STATE0))
			say("gauge: write failed\n");
	} else if (*args) {
		say("usage: gauge [keep on|off | cal]\n");
		return;
	}
	uint8_t mode;
	if (bcmpmu_read(1, FG_OPMODE, &mode)) {
		say("gauge: read failed\n");
		return;
	}
	if ((mode & FG_OPMODE_STATES) == FG_STOP_IN_STATE0)
		say("gauge: stops in PMU state 0, taken as %ld uA there (a2 %02x)\n",
		    (long)sleep_ua, mode);
	else if (!(mode & FG_OPMODE_STATES))
		say("gauge: counts in PMU state 0 too (a2 %02x)\n", mode);
	else
		say("gauge: a2 %02x\n", mode);
	say("gauge: %ld mAs over %lu s counted, %lu s uncounted since boot\n",
	    (long)(gauge_uas / 1000), (unsigned long)(gauge_counted_ms / 1000),
	    (unsigned long)(gauge_sleep_ms / 1000));
}

static uint32_t battery_next_ms(void)
{
	if (!pmu_ready)
		return UINT32_MAX;
	if (!polled || force_poll)
		return 1;
	uint32_t now = time_ms(), left = ms_left(poll_at, poll_period(), now);
	if (cal_pending) {
		uint32_t cal_left = ms_left(cal_at, FG_CAL_MS, now);
		if (cal_left < left)
			left = cal_left;
	}
	return left;
}

static uint32_t battery_percent(void)
{
	if (!have_charge)
		return 50;
	if (full)
		return 100;
	int64_t capacity = full_charge_uas();
	uint32_t percent = (uint32_t)((charge_uas * 100 + capacity / 2) / capacity);
	if (!percent)
		percent = 1;
	if (!present && percent > cutoff_cap)
		percent = cutoff_cap;
	return percent;
}

static bool battery_charging(void)
{
	return charging;
}

static uint32_t battery_voltage(void)
{
	return battery_mv;
}

static int32_t battery_current(void)
{
	/* board.h reports discharging current as positive; the gauge counts charging positive. */
	return -battery_ua;
}

static int32_t battery_average(void)
{
	return -average_ua;
}

static const char *battery_status(void)
{
	return status;
}

const struct battery_driver battery_bcmpmu = {
	.init = battery_init,
	.poll = battery_poll,
	.get_next_ms = battery_next_ms,
	.get_percent = battery_percent,
	.is_charging = battery_charging,
	.has_cable = bcmpmu_is_vbus_present,
	.is_on_usb = bcmpmu_is_vbus_present,
	.cable_irq_init = cable_irq_init,
	.take_cable_irq = bcmpmu_take_vbus_irq,
	.set_asleep = battery_asleep,
	.read_mv = battery_voltage,
	.read_ua = battery_current,
	.take_avg_ua = battery_average,
	.read_status = battery_status,
};
