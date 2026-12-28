/* Safety and policy checks for the BCM59054 battery and charger driver. */
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "board/board.h"
#include "soc/bcm23550/battery_bcmpmu.c"
#include "check.h"

static uint8_t regs[2][256];
static uint16_t adc_raw[16];
static uint32_t now;
static unsigned cell_gpio, power_off_arm_calls, reboot_calls;
static bool vbus_on, showing;
static jmp_buf reboot_env;

uint32_t time_ms(void)
{
	return now;
}

void delay_ms(uint32_t ms)
{
	now += ms;
}

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
	CHECK(n == CELL_ID_GPIO && dir == GPIO_INPUT);
}

unsigned gpio_get(unsigned n)
{
	CHECK(n == CELL_ID_GPIO);
	return cell_gpio;
}

int bcmpmu_read(uint8_t map, uint8_t reg, uint8_t *val)
{
	if (map >= 2)
		return -1;
	*val = regs[map][reg];
	return 0;
}

int bcmpmu_write(uint8_t map, uint8_t reg, uint8_t val)
{
	if (map >= 2)
		return -1;
	if (map == 1 && reg == FG_CTRL2)
		val &= (uint8_t)~(FG_FREEZE_READ | FG_FREEZE_SAMPLE | FG_RESET);
	regs[map][reg] = val;
	return 0;
}

int bcmpmu_update(uint8_t map, uint8_t reg, uint8_t mask, uint8_t val)
{
	if (map >= 2)
		return -1;
	regs[map][reg] = (uint8_t)((regs[map][reg] & ~mask) | (val & mask));
	return 0;
}

int bcmpmu_adc_read(uint8_t channel, uint16_t *raw)
{
	*raw = adc_raw[channel & 15];
	return 0;
}

void bcmpmu_power_off(void)
{
}

void power_off_arm(void)
{
	power_off_arm_calls++;
}

void reboot(void)
{
	reboot_calls++;
	longjmp(reboot_env, 1);
}

void bcmpmu_poll_irqs(void)
{
}

bool bcmpmu_is_vbus_present(void)
{
	return vbus_on;
}

void bcmpmu_vbus_irq_init(void)
{
}

bool bcmpmu_take_vbus_irq(void)
{
	return false;
}

bool display_is_showing(void)
{
	return showing;
}

static void say_nothing(const char *fmt, ...)
{
}

static char said[128];

static void say_captured(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(said, sizeof said, fmt, ap);
	va_end(ap);
}

void bcmpmu_set_charger_cb(void (*fn)(uint8_t int1, uint8_t int2, uint8_t int3, uint8_t int4))
{
	(void)fn;
}

static void set_current_ma(int ma)
{
	/* Positive ma = charging in gauge raw units. */
	int raw = ma * 1000 / FG_SCALE * 4;
	regs[1][FG_CURRENT_SAMPLE] = (uint8_t)((raw >> 8) & 0xff);
	regs[1][FG_CURRENT_SAMPLE + 1] = (uint8_t)(raw & 0xff);
}

static void step_poll(uint32_t dt_ms)
{
	now += dt_ms;
	battery_poll();
}

/* The vendor needs 7 readings in a row, one per charging algorithm step. */
#define EOC_READINGS (FG_EOC_CNT_THRLD + 2)

static void algo_steps(unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		step_poll(CHARG_ALGO_POLL_TIME_MS);
}

static bool hosten(void)
{
	return regs[0][MBCCTRL3] & MBCCTRL3_USB_HOSTEN;
}

static bool sw_eoc(void)
{
	return regs[0][MBCCTRL9] & MBCCTRL9_SW_EOC;
}

static void setup_env(bool plugged)
{
	vbus_on = plugged;
	regs[0][ENV_BASE + ENV1] = 0;
	/* Live BCM59054 reports 0x0f (no ENV2_USB_VALID) while MBCCTRL3_USB_HOSTEN is clear. */
	regs[0][ENV_BASE + ENV2] = plugged ? (ENV2_CHARGER_PRESENT | ENV2_UBPD_INT) : 0;
	regs[0][ENV_BASE + ENV3] = 0;
	regs[0][ENV_BASE + ENV4] = plugged ? ENV4_VBUS : 0;
	regs[0][ENV_BASE + ENV5] = ENV5_BAT_PRESENT;
	regs[0][ENV_BASE + ENV6] = 0;
}

int main(void)
{
	memset(regs, 0, sizeof regs);
	regs[0][0x1e] = 0x54; /* BCM59054 PMUID */
	cell_gpio = 0;        /* Sony_0 (390 mAh) */
	adc_raw[0] = 853;     /* ~4000 mV */
	adc_raw[5] = 230;     /* 25.0 C */
	adc_raw[14] = 610;    /* ~29.5 C die */
	set_current_ma(250);
	setup_env(true);
	/* ENV4[0] can read 0 when OTG_SHUTDOWNB is clear; ENV2 reports USB_VALID. */
	regs[0][ENV_BASE + ENV4] = 0;

	battery_init();
	CHECK(pmu_ready && limits_ready);
	/* Reset first, then the boot calibration, not cleared by later strobes. */
	CHECK(gauge_ready && cal_pending && (regs[1][FG_CTRL2] & FG_FAST_CAL));
	CHECK(battery_next_ms() == 1);
	CHECK((regs[0][0x45] & 0x3f) == 0x34);
	CHECK((regs[0][0x47] & 0x1f) == 0x18);
	CHECK((regs[0][0x4a] & 0x0f) == 0x0f);
	CHECK(regs[1][0xcc] == 0x4f && regs[1][0xd0] == 0x05 && regs[1][0xd3] == 0x18);
	CHECK((regs[0][MBCCTRL1] & MBCCTRL1_TCH_2_0_MASK) == MBCCTRL1_TCH_2_0_MASK);
	CHECK(regs[0][MBCCTRL5] & MBCCTRL5_BC12_EN);

	/* The first current sample comes once the boot calibration has settled. */
	step_poll(FG_CAL_MS);
	CHECK(battery_charging() && !have_current);

	/* Normal temperature charging: 497 mA, float 0x14, board.h sign negative while charging. */
	step_poll(1000);
	CHECK(battery_charging());
	CHECK((regs[0][MBCCTRL10] & 0x0f) == CURRENT_497_MA);
	CHECK((regs[0][MBCCTRL7] & 0x1f) == FLOAT_NORMAL);
	CHECK(!(regs[0][MBCCTRL2] & MBCCTRL2_SW_TMR_EN));
	CHECK(battery_current() < 0);
	/* Booted on the cable: no second calibration at the first poll. */
	CHECK(!cal_pending && (regs[1][FG_CTRL2] & FG_FAST_CAL));

	/* USB port disabled or USB overvoltage stops charging. */
	regs[0][ENV_BASE + ENV2] |= ENV2_USB_PORT_DISABLED;
	step_poll(1000);
	CHECK(!battery_charging());
	regs[0][ENV_BASE + ENV2] = ENV2_CHARGER_PRESENT | ENV2_UBPD_INT | ENV2_USB_OV;
	step_poll(1000);
	CHECK(!battery_charging());
	regs[0][ENV_BASE + ENV2] = ENV2_CHARGER_PRESENT | ENV2_UBPD_INT;
	step_poll(1000);
	CHECK(battery_charging());

	/* Sony_0 between 5.1 C and 12.1 C (raw 378 = 10.0 C) must NOT charge. */
	adc_raw[5] = 378;
	step_poll(1000);
	CHECK(!battery_charging());

	/* Hysteresis: must rise above 12.1 + 3.0 = 15.1 C (raw 312 = 16.0 C) to resume. */
	adc_raw[5] = 333; /* 14.0 C */
	step_poll(1000);
	CHECK(!battery_charging());
	adc_raw[5] = 312; /* 16.0 C */
	step_poll(1000);
	CHECK(battery_charging());

	/* Above 43 C (raw 113 = 45.0 C): step down to 265 mA and Sony_0 warm float 0x0e. */
	adc_raw[5] = 113;
	step_poll(1000);
	CHECK(battery_charging());
	CHECK((regs[0][MBCCTRL10] & 0x0f) == CURRENT_265_MA);
	CHECK((regs[0][MBCCTRL7] & 0x1f) == 0x0e);

	/* Warm-zone EOC terminates at Sony_0's 4165 mV threshold, not 4315 mV. */
	adc_raw[0] = 890; /* ~4171 mV */
	set_current_ma(15);
	algo_steps(EOC_READINGS);
	CHECK(!battery_charging() && full);

	/* Warm-zone recharge below 4165 - 100 = 4065 mV. */
	adc_raw[0] = 860; /* ~4031 mV */
	set_current_ma(200);
	algo_steps(1);
	CHECK(battery_charging() && !full);

	/* At 55 C (raw 79): stop charging. */
	adc_raw[5] = 79;
	step_poll(1000);
	CHECK(!battery_charging());

	/* Back to 25 C: EOC after 7 low-current readings (>= 4315 mV, 0 < I <= 19 mA). */
	adc_raw[5] = 230;
	step_poll(1000);
	CHECK(battery_charging());
	adc_raw[0] = 922; /* ~4321 mV */
	set_current_ma(15);
	algo_steps(EOC_READINGS - 1);
	CHECK(battery_charging() && !full);
	/* A reading above the EOC current starts the count again. */
	set_current_ma(100);
	algo_steps(1);
	set_current_ma(15);
	algo_steps(EOC_READINGS - 1);
	CHECK(battery_charging() && !full && eoc_cnt == EOC_READINGS - 1);
	/* The 1 s cable polls between steps do not count. */
	for (unsigned i = 0; i < 29; i++)
		step_poll(1000);
	CHECK(battery_charging() && !full);
	step_poll(1000);
	CHECK(!battery_charging() && full && !hosten() && sw_eoc());
	CHECK(battery_percent() == 100);

	/* Below the recharge level just after stopping, it stays full until the next step. */
	adc_raw[0] = 898; /* ~4209 mV */
	set_current_ma(-5);
	for (unsigned i = 0; i < 29; i++)
		step_poll(1000);
	CHECK(!battery_charging() && full && !hosten() && sw_eoc());
	adc_raw[0] = 900; /* ~4218 mV */
	step_poll(1000);
	CHECK(!battery_charging() && full && !hosten() && sw_eoc());

	/* Sitting full for hours does not stop the charging for good. */
	step_poll(5 * 60 * 60 * 1000);
	CHECK(!battery_charging() && full && !timed_out);

	/* Unplugging after full and replugging clears MBCCTRL9_SW_EOC and resumes charging. */
	setup_env(false);
	step_poll(1000);
	CHECK(!battery_charging() && !present && !full);
	adc_raw[0] = 853; /* ~4000 mV */
	set_current_ma(250);
	setup_env(true);
	step_poll(1000);
	CHECK(battery_charging());
	CHECK((regs[0][MBCCTRL9] & MBCCTRL9_EOC_DET_MODE) && !sw_eoc());
	step_poll(FG_CAL_MS);

	/* Reaching EOC again, then recharging below 4215 mV turns the charger back on. */
	adc_raw[0] = 922; /* ~4321 mV */
	set_current_ma(15);
	algo_steps(EOC_READINGS);
	CHECK(!battery_charging() && full && !hosten() && sw_eoc());
	adc_raw[0] = 895; /* ~4195 mV */
	set_current_ma(-5);
	algo_steps(1);
	CHECK(battery_charging() && !full && !timed_out && hosten() && !sw_eoc());

	/* No total charge time limit: a long charge keeps going. */
	for (unsigned i = 0; i < 5 * 60; i++)
		step_poll(60 * 1000);
	CHECK(battery_charging() && !timed_out && !(regs[0][MBCCTRL2] & MBCCTRL2_SW_TMR_EN));

	/* A PMU timer expiry still stops the charge until an unplug. */
	regs[0][ENV_BASE + ENV6] = ENV6_TIMER_EXPIRED & BIT(7);
	step_poll(1000);
	CHECK(!battery_charging() && timed_out);
	regs[0][ENV_BASE + ENV6] = 0;
	step_poll(1000);
	CHECK(!battery_charging() && timed_out);
	setup_env(false);
	step_poll(1000);
	CHECK(!timed_out);
	setup_env(true);
	step_poll(1000);
	CHECK(battery_charging());
	charger_irq(0, 0, INT3_TIMERS & BIT(0), 0);
	CHECK(!battery_charging() && timed_out);
	step_poll(1000);
	CHECK(!battery_charging());

	/* 68 C thermal emergency triggers power_off_arm + reboot. */
	adc_raw[5] = 47; /* 70.0 C */
	if (!setjmp(reboot_env))
		step_poll(1000);
	CHECK(!battery_charging() && emergency && power_off_arm_calls == 1 && reboot_calls == 1);

	/* Re-init as Sony_1 (420 mAh): 17.1 C normal zone, 4043 mV warm EOC, 0x09 warm float. */
	emergency = false;
	must_stop = false;
	polled = false;
	charging = false;
	present = false;
	status = NULL;
	zone = ZONE_NORMAL;
	reset_session();
	memset(regs, 0, sizeof regs);
	regs[0][0x1e] = 0x54;
	cell_gpio = 1;
	adc_raw[0] = 853; /* ~4000 mV */
	adc_raw[5] = 323; /* 15.0 C (cool zone for Sony_1: 5.1..17.1 C) */
	adc_raw[14] = 610;
	set_current_ma(200);
	setup_env(true);
	battery_init();
	CHECK(pmu_ready && limits_ready && cell == &cells[1]);
	step_poll(1000);
	CHECK(battery_charging());
	CHECK((regs[0][MBCCTRL10] & 0x0f) == CURRENT_265_MA);
	CHECK((regs[0][MBCCTRL7] & 0x1f) == FLOAT_NORMAL);

	/* Above 17.1 + 3.0 = 20.1 C (raw 230 = 25.0 C) enters normal zone (497 mA). */
	adc_raw[5] = 230;
	step_poll(1000);
	CHECK(battery_charging() && (regs[0][MBCCTRL10] & 0x0f) == CURRENT_497_MA);

	/* Sony_1 warm zone: 265 mA, float 0x09, EOC at 4043 mV. */
	adc_raw[5] = 113; /* 45.0 C */
	step_poll(1000);
	CHECK(battery_charging());
	CHECK((regs[0][MBCCTRL10] & 0x0f) == CURRENT_265_MA);
	CHECK((regs[0][MBCCTRL7] & 0x1f) == 0x09);
	/* Sony_1's warm zone has no CV phase: any charging current counts. */
	adc_raw[0] = 865; /* ~4054 mV (>= 4043 mV) */
	set_current_ma(200);
	algo_steps(EOC_READINGS);
	CHECK(!battery_charging() && full);

	/* Thermistor hotter than table (< 34 raw, > 80 C) still triggers thermal emergency. */
	adc_raw[5] = 20;
	if (!setjmp(reboot_env))
		step_poll(1000);
	CHECK(!battery_charging() && emergency && power_off_arm_calls == 2 && reboot_calls == 2);

	/* A minute the gauge stopped for, with the screen off asleep: the vendor's 1.45 mA. */
	CHECK(gauge_ready && (regs[1][FG_OPMODE] & FG_OPMODE_STATES) == FG_STOP_IN_STATE0);
	battery_asleep(true);
	CHECK(sleep_ua == SLEEP_UA_BLANK);
	memset(&regs[1][FG_ACCUMULATOR], 0, 8);
	regs[1][FG_ACCUMULATOR] = FG_VALID;
	regs[1][FG_ACCUMULATOR + 6] = 1920 >> 8;
	regs[1][FG_ACCUMULATOR + 7] = 1920 & 0xff;
	have_charge = true;
	charge_uas = 100000000;
	CHECK(gauge_latch() && average_ua == -SLEEP_UA_BLANK &&
	      charge_uas == 100000000 - SLEEP_UA_BLANK * 60);
	/* Waking, the sleep since the last latch still counts as screen off. */
	battery_asleep(false);
	CHECK(sleep_ua == SLEEP_UA_BLANK);
	CHECK(gauge_latch() && sleep_ua == SLEEP_UA_LIT);
	showing = true;
	battery_asleep(true);
	CHECK(sleep_ua == SLEEP_UA_LIT);
	showing = false;

	bcmpmu_gauge_command("keep on", say_nothing);
	CHECK((regs[1][FG_OPMODE] & FG_OPMODE_STATES) == 0);
	bcmpmu_gauge_command("keep off", say_nothing);
	CHECK((regs[1][FG_OPMODE] & FG_OPMODE_STATES) == FG_STOP_IN_STATE0);

	regs[1][FG_CTRL2] = FG_FAST_CAL;
	regs[1][FG_OFFSET] = 0xff;
	regs[1][FG_OFFSET + 1] = 0xfd;
	uint32_t started = now;
	bcmpmu_gauge_command("cal", say_captured);
	CHECK((regs[1][FG_CTRL2] & FG_FAST_CAL) && now - started == FG_CAL_MS && !cal_pending);
	CHECK(!strcmp(said, "gauge: offset -3 before calibration, -3 after 500 ms (a1 02)\n"));

	/* Every cable change calibrates, without waiting in the poll; strobes keep the bit. */
	adc_raw[0] = 853;
	adc_raw[5] = 230;
	adc_raw[14] = 610;
	emergency = false;
	for (int plug = 0; plug < 2; plug++) {
		regs[1][FG_CTRL2] = 0;
		setup_env(plug);
		started = now;
		step_poll(CABLE_POLL_MS);
		CHECK(cal_pending && now == started + CABLE_POLL_MS &&
		      (regs[1][FG_CTRL2] & FG_FAST_CAL));
		CHECK(battery_next_ms() <= FG_CAL_MS);
		gauge_latch();
		CHECK(regs[1][FG_CTRL2] & FG_FAST_CAL);
		step_poll(FG_CAL_MS);
		CHECK(!cal_pending);
	}

	/* The coulomb counter's average is what board.h reports, not a sample's age. */
	CHECK(battery_bcmpmu.take_avg_ua && !battery_bcmpmu.get_ua_age_ms);

	/* Unplugged, the calibration's first sample stays out of the current. */
	setup_env(false);
	set_current_ma(-2809);
	int32_t before = battery_ua;
	step_poll(CABLE_POLL_MS);
	CHECK(!present && cal_pending && battery_ua == before);
	force_poll = true;
	step_poll(FG_CAL_MS);
	CHECK(!cal_pending && cal_settling && battery_ua == before);
	force_poll = true;
	step_poll(FG_SETTLE_MS - 1);
	CHECK(battery_ua == before && average_ua != -2809000);
	set_current_ma(-20);
	force_poll = true;
	step_poll(1);
	CHECK(battery_ua < 0 && battery_ua > -21000);

	/* Off the cable a minute between readings, above 3.6 V. */
	CHECK(battery_next_ms() == BATTERY_POLL_MS);

	/* Under load a reading sags; one alone does not empty the battery. */
	adc_raw[0] = 789; /* ~3698 mV */
	for (unsigned i = 0; i < VBAT_WINDOW; i++)
		step_poll(BATTERY_POLL_MS);
	charge_uas = full_charge_uas() / 2;
	CHECK(battery_percent() == 50);
	adc_raw[0] = 723; /* ~3389 mV, below EMPTY_MV */
	step_poll(BATTERY_POLL_MS);
	CHECK(battery_percent() == 50 && battery_next_ms() == BATTERY_POLL_MS);
	adc_raw[0] = 789;
	for (unsigned i = 0; i < 2 * VBAT_WINDOW; i++)
		step_poll(BATTERY_POLL_MS);
	CHECK(battery_percent() == 50);

	/* Staying low (Sony_1 now), it steps down to a cutoff and then to empty. */
	adc_raw[0] = 736; /* ~3450 mV, below cutoff_2 */
	for (unsigned i = 0; i < VBAT_WINDOW + CUTOFF_READINGS; i++)
		step_poll(battery_next_ms());
	CHECK(battery_percent() == 2 && battery_next_ms() == LOW_POLL_MS);
	adc_raw[0] = 723;
	for (unsigned i = 0; i < CUTOFF_READINGS - 1; i++)
		step_poll(battery_next_ms());
	CHECK(battery_percent() == 2);
	uint32_t prev = battery_percent();
	for (unsigned i = 0; i < VBAT_WINDOW + 2 * CUTOFF_READINGS; i++) {
		step_poll(battery_next_ms());
		CHECK(battery_percent() <= prev);
		prev = battery_percent();
	}
	CHECK(battery_percent() == 0);
	/* Back on the cable, the cap goes. */
	setup_env(true);
	step_poll(LOW_POLL_MS);
	CHECK(present && battery_percent() > 40);

	if (!failures)
		printf("battery_bcmpmu: ok\n");
	return failures != 0;
}
