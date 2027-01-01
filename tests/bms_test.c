/* The fuel gauge on a fake PMIC whose ADC and SPMI reads fail on demand.
 * A failed SPMI read leaves garbage in the buffer, so that using it shows. */
#include <stdio.h>
#include <string.h>
#include "soc/qcom/bms.c"
#include "check.h"

#undef lut_temp
#undef lut_pc
#undef fcc_mah
#undef ocv_mv

#define CODE_0V    0x6000
#define CODE_625MV (CODE_0V + 6400)
#define CODE_1V25  (CODE_0V + 12800)
#define CODE_1V8   (CODE_0V + 18432)
#define CODE_25C   30685

static struct battery_cell test_cells[] = {
	{ .name = "small", .id_kohm = 10, .rbatt_mohm = 100 },
	{ .name = "large", .id_kohm = 68, .rbatt_mohm = 200 },
};
static struct board_battery test_battery = {
	.lut_temp = { -20, 0, 25, 40, 60 },
	.fcc_mah = { 400, 400, 400, 400, 400 },
	.cutoff_uv = 3400000,
	.low_uv = 3500000,
	.cells = test_cells,
	.ncells = 2,
};
static struct board test_board = { .rsense_uohm = 10000, .battery = &test_battery };
const struct board *board = &test_board;

static uint8_t regs[0x10000];
static uint32_t now_sec, fail_addr, charger_soc;
static bool animating, fail_vadc, cable, charging, current_fails, bias_missing;
static int battery_uv, temp_code, fail_channel;
static int32_t current_ua;
static unsigned fail_after, counter_reads;

uint64_t timer_count(void)
{
	return now_sec;
}

uint32_t timer_hz(void)
{
	return 1;
}

void delay_us(uint32_t duration_us)
{
	(void)duration_us;
}

const char *fmt_decidegrees(int decidegrees)
{
	(void)decidegrees;
	return "";
}

bool frame_is_busy(void)
{
	return animating;
}

int spmi_read(uint32_t addr, uint8_t *buf, unsigned len)
{
	bool failed = addr == fail_addr && !(fail_after && fail_after--);
	counter_reads += addr == BMS_CC_DATA0;
	for (unsigned i = 0; i < len; i++)
		buf[i] = failed ? 0x5b : regs[addr + i];
	return failed ? -EIO : 0;
}

uint8_t pmic_read(uint32_t addr)
{
	return addr == fail_addr ? 0 : regs[addr];
}

void pmic_write(uint32_t addr, uint8_t val)
{
	regs[addr] = val;
	if (addr == BMS_CC_CLEAR_CTL && (val & CLEAR_CC))
		memset(regs + BMS_CC_DATA0, 0, 5);
}

int pmic_measure_vadc_raw(uint8_t chan, uint8_t settle)
{
	(void)settle;
	if (fail_vadc || chan == fail_channel)
		return -ETIMEDOUT;
	switch (chan) {
	case CHAN_REF_625MV:
		return CODE_625MV;
	case CHAN_REF_1250MV:
		return CODE_1V25;
	case CHAN_GND_REF:
		return CODE_0V;
	case CHAN_VDD_VADC:
		return CODE_1V8;
	case CHAN_DIE_TEMP:
		return CODE_25C;
	case CHAN_VBAT_SNS:
		return CODE_625MV +
		       (int)(((int64_t)(battery_uv + 3500) / 3 - 625000) * 6400 / 625000);
	case CHAN_BATT_THERM:
		return temp_code;
	case CHAN_BATT_ID:
		return CODE_0V + 9216;
	}
	return -EINVAL;
}

int pmic_measure_iadc_gain(void)
{
	return 3291;
}

int pmic_measure_battery_ua(int32_t *battery_ua)
{
	if (current_fails)
		return -EIO;
	*battery_ua = current_ua;
	return 0;
}

uint32_t pmic_measure_battery_mv(void)
{
	return (uint32_t)battery_uv / 1000;
}

int32_t pmic_take_battery_avg_ua(void)
{
	return current_ua;
}

void pmic_iadc_trim(void)
{
}

int pmic_read_battery_status(void)
{
	return charging ? BAT_CHARGING : BAT_DISCHARGING;
}

const char *pmic_read_charger_status(void)
{
	return "";
}

bool pmic_is_charging(void)
{
	return charging;
}

void pmic_charger_configure(void)
{
}

bool pmic_has_therm_bias(void)
{
	return !bias_missing;
}

void pmic_charger_poll(uint32_t soc)
{
	charger_soc = soc;
}

bool vbus_is_present(void)
{
	return cable;
}

void vbus_irq_init(void)
{
}

bool vbus_take_irq(void)
{
	return false;
}

static void set_vsense_ua(int load_ua)
{
	int reading = (int)((int64_t)load_ua * RSENSE_UOHM / 1000000 * 100000 / 542535);
	regs[BMS_VSENSE_AVG] = (uint8_t)reading;
	regs[BMS_VSENSE_AVG + 1] = (uint8_t)(reading >> 8);
}

static void set_ocv(int ocv_uv)
{
	int code = CODE_0V + (int)((int64_t)(ocv_uv + 3500) / 3 * 1000 / 97656);
	regs[BMS_OCV_FOR_SOC] = (uint8_t)code;
	regs[BMS_OCV_FOR_SOC + 1] = (uint8_t)(code >> 8);
}

static void fill_tables(void)
{
	for (int i = 0; i < 31; i++) {
		test_battery.lut_pc[i] = (uint8_t)(100 - i * 10 / 3);
		for (int j = 0; j < 5; j++)
			test_battery.ocv_mv[i][j] = (uint16_t)(3300 + test_battery.lut_pc[i] * 10);
	}
	for (unsigned i = 0; i < ARRAY_SIZE(test_cells); i++)
		for (int row = 0; row < 31; row++)
			for (int j = 0; j < 5; j++)
				test_cells[i].rbatt_sf[row][j] = 100;
}

static void poll_for(unsigned secs)
{
	while (secs--) {
		now_sec++;
		battery_pmic.poll();
	}
}

static void reads_working(void)
{
	fail_addr = fail_after = 0;
	fail_channel = -1;
	fail_vadc = current_fails = bias_missing = false;
}

/* The gauge as it was before its init, with a stored value of soc. */
static void reset_gauge(int soc, int ocv_uv)
{
	memset(regs, 0, sizeof regs);
	reads_working();
	animating = cable = charging = false;
	now_sec += 1000;
	temp = 250;
	temp_code = CODE_0V + 9359;
	last_ocv_uv = last_ocv_temp = 0;
	prev_ocv_raw = ocv_reading_at_100 = -1;
	sw_cc_uah = last_cc_uah = 0;
	have_last_cc = false;
	first_uuc = first_soc = true;
	prev_pc_unusable = calculated_soc = last_soc = last_soc_est = held_soc = NONE;
	soc_at_cv = prev_chg_soc = charging_adjusted_ocv = NONE;
	last_soc_invalid = last_soc_unbound = done_charging = low_voltage = false;
	cutoff_count = bad_voltage_count = 0;
	v0625_uv = v1250_uv = die_mc = 0;
	status = BAT_DISCHARGING;
	was_charging = shutdown_soc_invalid = false;
	memset(iavg_samples, 0, sizeof iavg_samples);
	iavg_index = iavg_num = prev_uuc_iavg_ma = 0;
	shutdown_iavg_ma = MIN_IAVG_MA;
	charge_start_sec = batt_id_failures = 0;
	catch_up_sec = 0;
	at_cutoff = fake_low = recalc_pending = started = read_failed = false;
	regs[BMS_IADC_CH_SEL] = BMS_IADC_EXT_RSENSE;
	regs[BMS_SOC_STORAGE] = (uint8_t)((soc + 1) << 1);
	current_ua = 10000;
	set_vsense_ua(10000);
	set_ocv(ocv_uv);
	battery_uv = ocv_uv - 2000;
}

static void test_failed_voltage(void)
{
	reset_gauge(10, 3410000);
	battery_uv = 3480000;
	battery_pmic.init();
	poll_for(30);
	int before = last_soc;
	bool low_before = low_voltage;
	CHECK(before > 0 && before < 15);

	CHECK(vbat_uv() > 3470000 && vbat_uv() < 3490000);
	fail_channel = CHAN_VBAT_SNS;
	CHECK(vbat_uv() < 0);
	fail_channel = CHAN_REF_625MV;
	CHECK(vbat_uv() < 0);
	fail_channel = CHAN_REF_1250MV;
	CHECK(vbat_uv() < 0);

	fail_channel = -1;
	fail_vadc = true;
	poll_for(300);
	CHECK(last_soc == before && !at_cutoff && !cutoff_count && low_voltage == low_before);
	CHECK(battery_pmic.get_percent() == (uint32_t)before);

	/* The charge ran out by the counter, with no voltage to confirm it. */
	last_ocv_uv = 3300000;
	poll_for(300);
	CHECK(last_soc == 1);

	reads_working();
	battery_uv = 3350000;
	poll_for(300);
	CHECK(last_soc == 0);
	fail_vadc = true;
	poll_for(60);
	CHECK(last_soc == 0);
}

static void test_failures_between_low_voltages(void)
{
	reset_gauge(10, 3410000);
	battery_pmic.init();
	struct params params = { .fcc_uah = 400000, .rbatt_mohm = 200, .uuc_uah = 20000 };
	battery_uv = 3410000;
	for (int i = 0; i < CUTOFF_CONFIRM; i++)
		CHECK(adjust_soc(&params, 5) > 0);
	int count = cutoff_count;
	CHECK(count == CUTOFF_CONFIRM);
	fail_vadc = true;
	for (int i = 0; i < 10; i++)
		CHECK(adjust_soc(&params, 5) == 5);
	CHECK(cutoff_count == count);
	fail_vadc = false;
	CHECK(adjust_soc(&params, 5) == 0 && at_cutoff);
}

static void test_failed_voltage_on_cable(void)
{
	reset_gauge(50, 3800000);
	cable = true;
	battery_pmic.init();
	fail_vadc = true;
	poll_for(400);
	CHECK(!bad_voltage_count && last_soc > 45);

	reads_working();
	battery_uv = 3000000;
	poll_for(400);
	CHECK(bad_voltage_count == PROTECT_COUNT);
	fail_vadc = true;
	poll_for(60);
	CHECK(bad_voltage_count == PROTECT_COUNT);
}

static void test_failed_voltage_while_charging(void)
{
	reset_gauge(50, 3800000);
	battery_pmic.init();
	struct params params = { .fcc_uah = 400000, .rbatt_mohm = 200, .uuc_uah = 20000 };
	status = BAT_CHARGING;
	soc_at_cv = 80;
	prev_chg_soc = 95;
	fail_vadc = true;
	CHECK(adjust_soc(&params, 90) == 95);
}

static void test_failed_current(void)
{
	reset_gauge(50, 3800000);
	battery_pmic.init();
	current_ua = 30000;
	CHECK(battery_pmic.read_ua() == 30000);
	current_fails = true;
	CHECK(battery_pmic.read_ua() == 30000);
	poll_for(60);
	CHECK(last_soc >= 49 && last_soc <= 50);
}

static void test_failed_monitor_reads(void)
{
	reset_gauge(50, 3800000);
	battery_pmic.init();
	poll_for(60);
	int soc_before = last_soc, ocv_before = last_ocv_uv, raw = 1234, load_ua = 1234;
	int64_t cc_before = sw_cc_uah, counted = 1234;
	CHECK(soc_before == 50);

	static const uint32_t counters[] = { BMS_OCV_FOR_SOC, BMS_CC_DATA0 };
	for (unsigned i = 0; i < ARRAY_SIZE(counters); i++) {
		fail_addr = counters[i];
		CHECK(read_raw(&raw, &counted) == -EIO && raw == 1234 && counted == 1234);
		CHECK(!regs[BMS_CC_DATA_CTL]);
		poll_for(120);
		CHECK(last_soc == soc_before && last_ocv_uv == ocv_before &&
		      sw_cc_uah == cc_before && read_failed);
	}
	fail_addr = BMS_VSENSE_AVG;
	CHECK(battery_ua(&load_ua) == -EIO && load_ua == 1234 && !regs[BMS_CC_DATA_CTL]);
	have_last_cc = false;
	uint32_t tm_before = tm_sec;
	recalculate();
	CHECK(last_soc == soc_before && sw_cc_uah == cc_before && tm_sec == tm_before);

	/* What was counted meanwhile is still there: 1 % of the cell. */
	reads_working();
	regs[BMS_CC_DATA0 + 2] = 0x28;
	poll_for(1);
	CHECK(!read_failed && sw_cc_uah > cc_before && last_ocv_uv == ocv_before);

	fail_addr = BMS_SOC_STORAGE;
	uint8_t stored = regs[BMS_SOC_STORAGE];
	poll_for(60);
	CHECK(regs[BMS_SOC_STORAGE] == stored);
}

static void test_retry_during_animation(void)
{
	reset_gauge(50, 3800000);
	battery_pmic.init();
	animating = true;
	fail_addr = BMS_CC_DATA0;
	for (unsigned i = 0; i < CALC_MS / 1000 && !read_failed; i++)
		poll_for(1);
	CHECK(read_failed);
	for (int i = 0; i < 2; i++) {
		unsigned reads_before = counter_reads;
		poll_for(STATUS_DEFER_S - 1);
		CHECK(counter_reads == reads_before);
		poll_for(1);
		CHECK(counter_reads == reads_before + 1);
	}
	reads_working();
	poll_for(STATUS_DEFER_S);
	CHECK(!read_failed);
}

static void test_failed_start(void)
{
	static const uint32_t at_start[] = { BMS_IADC_CH_SEL, BMS_SOC_STORAGE, BMS_IAVG_STORAGE,
					     BMS_OCV_FOR_SOC, BMS_CC_DATA0,    PON_WARM_RESET1,
					     BMS_VSENSE_AVG };
	for (unsigned i = 0; i < ARRAY_SIZE(at_start); i++) {
		reset_gauge(60, 3800000);
		uint8_t stored = regs[BMS_SOC_STORAGE];
		fail_addr = at_start[i];
		battery_pmic.init();
		poll_for(30);
		CHECK(!started && last_soc == NONE && battery_pmic.get_percent() == 50);
		CHECK(charger_soc == 100);
		CHECK(regs[BMS_SOC_STORAGE] == stored &&
		      regs[BMS_IADC_CH_SEL] == BMS_IADC_EXT_RSENSE);
		reads_working();
		poll_for(1);
		CHECKF(started && last_soc == 60, "register %04x: %d", at_start[i], last_soc);
		poll_for(1);
		CHECK(charger_soc == 60);
	}
}

static void test_failed_warm_start(void)
{
	reset_gauge(60, 3800000);
	regs[PON_WARM_RESET1] = 1;
	fail_channel = CHAN_VBAT_SNS;
	battery_pmic.init();
	CHECK(!started && prev_ocv_raw < 0);
	reads_working();
	current_fails = true;
	poll_for(1);
	CHECK(!started && prev_ocv_raw < 0);
	reads_working();
	poll_for(1);
	CHECK(started && last_soc == 60);
}

static void test_failed_second_read(void)
{
	static const uint32_t addrs[] = { BMS_OCV_FOR_SOC, BMS_CC_DATA0, BMS_VSENSE_AVG };
	for (unsigned i = 0; i < ARRAY_SIZE(addrs); i++) {
		reset_gauge(60, 3800000);
		uint8_t stored = regs[BMS_SOC_STORAGE];
		fail_addr = addrs[i];
		fail_after = 1;
		battery_pmic.init();
		CHECK(prev_ocv_raw >= 0 && read_failed && calculated_soc == NONE);
		charging = cable = true;
		poll_for(5);
		charging = false;
		poll_for(5);
		CHECK(last_soc == NONE && regs[BMS_SOC_STORAGE] == stored);
		CHECK(battery_pmic.get_percent() == 50);
		reads_working();
		poll_for(1);
		CHECKF(started && last_soc == 60, "register %04x: %d", addrs[i], last_soc);
	}
}

static void test_status_change_without_soc(void)
{
	reset_gauge(60, 3800000);
	uint8_t stored = regs[BMS_SOC_STORAGE];
	charging = true;
	status_check();
	charging = false;
	status_check();
	CHECK(last_soc == NONE && regs[BMS_SOC_STORAGE] == stored);
}

static void test_failed_battery_id(void)
{
	reset_gauge(60, 3800000);
	fail_channel = CHAN_BATT_ID;
	battery_pmic.init();
	CHECK(!started);
	reads_working();
	poll_for(1);
	CHECK(started && cell == &test_cells[1]);

	reset_gauge(60, 3800000);
	fail_channel = CHAN_BATT_ID;
	battery_pmic.init();
	poll_for(BATT_ID_ATTEMPTS - 2);
	CHECK(!started);
	poll_for(1);
	CHECK(started && cell == &test_cells[0] && last_soc == 60);
}

static void test_start_without_calibration(void)
{
	static const int channels[] = { CHAN_REF_625MV, CHAN_REF_1250MV };
	for (unsigned i = 0; i < ARRAY_SIZE(channels); i++) {
		reset_gauge(60, 3800000);
		fail_channel = channels[i];
		CHECK(vadc_calibrate() == -EIO);
		battery_pmic.init();
		poll_for(30);
		CHECK(!started && prev_ocv_raw < 0 && last_soc == NONE);
		reads_working();
		poll_for(1);
		CHECK(started && last_soc == 60 && v1250_uv > v0625_uv);
	}
}

static void test_failed_calibration(void)
{
	reset_gauge(50, 3800000);
	battery_pmic.init();
	int ref_625 = v0625_uv, ref_1250 = v1250_uv, die = die_mc;
	CHECK(ref_625 && ref_1250 > ref_625 && die > 20000 && die < 30000);
	static const int channels[] = { CHAN_REF_625MV, CHAN_REF_1250MV, CHAN_DIE_TEMP };
	for (unsigned i = 0; i < ARRAY_SIZE(channels); i++) {
		fail_channel = channels[i];
		CHECK(!vadc_calibrate());
		CHECK(v0625_uv == ref_625 && v1250_uv == ref_1250 && die_mc == die);
	}
}

static void test_failed_temperature(void)
{
	reset_gauge(50, 3800000);
	battery_pmic.init();
	temp_code = CODE_0V + 1249 * 18432 / 1800;
	poll_for(30);
	int cold = temp;
	CHECK(cold > -10 && cold < 10);
	fail_channel = CHAN_BATT_THERM;
	poll_for(30);
	CHECK(temp == cold);
}

static void test_thermistor_without_bias(void)
{
	reset_gauge(50, 3800000);
	temp_code = CODE_0V;
	int measured = 1234;
	bias_missing = true;
	CHECK(!pmic_measure_battery_temp(&measured) && measured == 1234);
	battery_pmic.init();
	poll_for(30);
	CHECK(started && temp == 250);
	bias_missing = false;
	temp_code = CODE_0V + 1249 * 18432 / 1800;
	CHECK(pmic_measure_battery_temp(&measured) && measured > -10 && measured < 10);
}

int main(void)
{
	fill_tables();
	test_failed_voltage();
	test_failures_between_low_voltages();
	test_failed_voltage_on_cable();
	test_failed_voltage_while_charging();
	test_failed_current();
	test_failed_monitor_reads();
	test_retry_during_animation();
	test_failed_start();
	test_failed_warm_start();
	test_failed_second_read();
	test_status_change_without_soc();
	test_failed_battery_id();
	test_start_without_calibration();
	test_failed_calibration();
	test_failed_temperature();
	test_thermistor_without_bias();
	if (!failures)
		printf("bms: ok\n");
	return failures ? 1 : 0;
}
