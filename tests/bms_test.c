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
static bool cable, charging, bias_missing;
static int battery_uv, temp_code, fail_channel;
static int32_t current_ua;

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
	return false;
}

int spmi_read(uint32_t addr, uint8_t *buf, unsigned len)
{
	bool failed = addr == fail_addr;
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
	if (chan == fail_channel)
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

int32_t pmic_measure_battery_ua(void)
{
	return current_ua;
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
	fail_addr = 0;
	fail_channel = -1;
	bias_missing = false;
}

/* The gauge as it was before its init, with a stored value of soc. */
static void reset_gauge(int soc, int ocv_uv)
{
	memset(regs, 0, sizeof regs);
	reads_working();
	cable = charging = false;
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
	at_cutoff = fake_low = recalc_pending = started = false;
	regs[BMS_IADC_CH_SEL] = BMS_IADC_EXT_RSENSE;
	regs[BMS_SOC_STORAGE] = (uint8_t)((soc + 1) << 1);
	current_ua = 10000;
	set_vsense_ua(10000);
	set_ocv(ocv_uv);
	battery_uv = ocv_uv - 2000;
}

static void test_failed_start(void)
{
	static const uint32_t at_start[] = { BMS_IADC_CH_SEL, BMS_SOC_STORAGE, BMS_IAVG_STORAGE };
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
	test_failed_start();
	test_status_change_without_soc();
	test_failed_battery_id();
	test_failed_temperature();
	test_thermistor_without_bias();
	if (!failures)
		printf("bms: ok\n");
	return failures ? 1 : 0;
}
