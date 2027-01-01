/* The PMIC driver on faked SPMI registers, with reads that fail on demand.
 * A failed read leaves garbage in the buffer, so that using it shows. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "log.h"

#define irq_attach(irq, handler)             ((void)(handler))
#define gpio_irq_config(gpio, type, handler) ((void)(handler))
#include "soc/qcom/pmic.c"
#include "check.h"

static struct board test_board = {
	.rsense_uohm = 10000,
	.chg = { .vdd_max_mv = 4350,
		 .vdd_safe_mv = 4370,
		 .vin_min_mv = 4300,
		 .ibat_max_ma = 300,
		 .ibat_safe_ma = 300,
		 .iterm_ma = 50 },
};
const struct board *board = &test_board;
static struct qcom_chip test_chip;
const struct qcom_chip *chip = &test_chip;
const struct qcom_chip chip_8026;

static uint8_t regs[0x20000];
static uint32_t now_ms = 1000, fail_addr, fail_write_addr, tick_ms;
static unsigned fail_after, unlimited_charging;
static int fail_vadc_channel = -1, fail_iadc_channel = -1, kv_sets;
static int vadc_codes[16], iadc_codes[8];
static struct emmc_info card = { .ready = true };

uint32_t time_ms(void)
{
	return now_ms;
}

uint64_t timer_count(void)
{
	uint32_t now = now_ms;
	now_ms += tick_ms;
	return now / 1000;
}

uint32_t timer_hz(void)
{
	return 1;
}

void delay_us(uint32_t duration_us)
{
	(void)duration_us;
}

int spmi_read(uint32_t addr, uint8_t *buf, unsigned len)
{
	bool failed = addr == fail_addr && !(fail_after && fail_after--);
	failed |= addr == VADC_DATA && regs[VADC_CHAN_SEL] == fail_vadc_channel;
	failed |= addr == IADC_DATA && regs[IADC_CH_SEL] == fail_iadc_channel;
	for (unsigned i = 0; i < len; i++)
		buf[i] = failed ? 0x5b : regs[addr + i];
	return failed ? -EIO : 0;
}

static void set16(uint32_t addr, int value)
{
	regs[addr] = (uint8_t)value;
	regs[addr + 1] = (uint8_t)(value >> 8);
}

int spmi_write(uint32_t addr, const uint8_t *buf, unsigned len)
{
	if (addr == fail_write_addr)
		return -EIO;
	memcpy(regs + addr, buf, len);
	if (addr == CHGR_CHG_CTRL && (buf[0] & CHG_EN) && !(regs[CHGR_TCHG_MAX_EN] & BIT(7)))
		unlimited_charging++;
	if (addr == VADC_CONV_REQ) {
		regs[VADC_STATUS] = 1;
		set16(VADC_DATA, vadc_codes[regs[VADC_CHAN_SEL] & 15]);
	}
	if (addr == IADC_CONV_REQ) {
		regs[IADC_STATUS1] = 1;
		set16(IADC_DATA, iadc_codes[regs[IADC_CH_SEL] & 7]);
	}
	return 0;
}

uint8_t pmic_read(uint32_t addr)
{
	uint8_t value = 0;
	return spmi_read(addr, &value, 1) ? 0 : value;
}

void pmic_write(uint32_t addr, uint8_t val)
{
	spmi_write(addr, &val, 1);
}

int spmi_find_apid(uint32_t sid, uint32_t periph)
{
	(void)sid;
	(void)periph;
	return -1;
}

void spmi_irq_enable(int apid)
{
	(void)apid;
}

void spmi_irq_disable(int apid)
{
	(void)apid;
}

uint32_t spmi_read_irq_status(int apid)
{
	(void)apid;
	return 0;
}

void spmi_irq_clear(int apid, uint32_t bits)
{
	(void)apid;
	(void)bits;
}

void sched_irq(void)
{
}

unsigned gpio_get(unsigned gpio)
{
	(void)gpio;
	return 1;
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	(void)gpio;
	(void)enabled;
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
	(void)pin;
	(void)level;
}

const struct emmc_info *emmc_get_card(void)
{
	return &card;
}

int kv_get(const char *key, void *buf, unsigned size)
{
	(void)key;
	(void)buf;
	(void)size;
	return -1;
}

int kv_set(const char *key, const void *val, unsigned len)
{
	(void)key;
	(void)val;
	(void)len;
	kv_sets++;
	return 0;
}

static void set_rtc(uint32_t secs)
{
	for (int i = 0; i < 4; i++)
		regs[RTC_READ + i] = (uint8_t)(secs >> (8 * i));
}

static void test_rtc(void)
{
	uint32_t counter = 1234;
	fail_addr = RTC_READ;
	CHECK(rtc_counter(&counter) == -EIO && counter == 1234);
	CHECK(!rtc_is_valid() && rtc_read() == 0);
	test_chip.rtc_read_only = true;
	rtc_write(1700000000);
	CHECK(!kv_sets && !rtc_offset);

	fail_addr = 0;
	set_rtc(5000);
	CHECK(rtc_is_valid() && rtc_read() == 5000);
	rtc_write(1700000000);
	CHECK(kv_sets == 1 && rtc_read() == 1700000000);
	fail_addr = RTC_READ;
	now_ms += 70000;
	CHECK(rtc_is_valid() && rtc_read() == 1700000070);

	/* The second read, for a low byte of 0, is the one that fails. */
	fail_addr = 0;
	set_rtc(5120);
	CHECK(rtc_read() == 1700000120);
	set_rtc(5376);
	fail_addr = RTC_READ;
	fail_after = 1;
	CHECK(rtc_read() == 1700000120);
	fail_after = 0;

	test_chip.rtc_read_only = false;
	rtc_offset = 0;
	regs[RTC_CTRL] = RTC_ENABLE | 1;
	fail_addr = RTC_CTRL;
	rtc_write(6000);
	CHECK(regs[RTC_CTRL] == (RTC_ENABLE | 1) && !regs[RTC_WRITE] && !regs[RTC_WRITE + 1]);
	fail_addr = RTC_READ;
	rtc_write(6000);
	CHECK(regs[RTC_WRITE] == (6000 & 0xff) && regs[RTC_CTRL] == (RTC_ENABLE | 1));
	CHECK(rtc_read() == 6000);
	fail_addr = 0;
}

static void test_rtc_second_boundary(void)
{
	uint32_t counter;
	set_rtc(5001);
	tick_ms = 1000;
	CHECK(!rtc_counter(&counter) && counter == 5001);
	tick_ms = 0;
}

static void test_current(void)
{
	int32_t battery_ua = 1234;
	iadc_codes[IADC_CH_GAIN] = 30000;
	iadc_codes[IADC_CH_EXT_OFFSET] = 25000;
	iadc_codes[IADC_CH_EXT_RSENSE] = 24900;
	CHECK(!pmic_measure_battery_ua(&battery_ua) && battery_ua == 35700);
	static const int channels[] = { IADC_CH_GAIN, IADC_CH_EXT_OFFSET, IADC_CH_EXT_RSENSE };
	for (unsigned i = 0; i < ARRAY_SIZE(channels); i++) {
		fail_iadc_channel = channels[i];
		battery_ua = 1234;
		CHECK(pmic_measure_battery_ua(&battery_ua) == -EIO && battery_ua == 1234);
	}
	fail_iadc_channel = -1;
}

static void test_average(void)
{
	int64_t counted = 1234;
	fail_addr = BMS_SW_CC_DATA0;
	CHECK(cc_raw(&counted) == -EIO && counted == 1234 && !regs[BMS_CC_DATA_CTL]);
	CHECK(pmic_take_battery_avg_ua() == 0);
	fail_addr = 0;
	CHECK(pmic_take_battery_avg_ua() == 0);

	now_ms += 10000;
	regs[BMS_SW_CC_DATA0 + 1] = 0x40;
	int32_t average = pmic_take_battery_avg_ua();
	CHECK(average > 0);
	now_ms += 10000;
	regs[BMS_SW_CC_DATA0 + 1] = 0x80;
	fail_addr = BMS_SW_CC_DATA0;
	CHECK(pmic_take_battery_avg_ua() == average);
	now_ms += 10000;
	regs[BMS_SW_CC_DATA0 + 1] = 0xc0;
	fail_addr = 0;
	int32_t after = pmic_take_battery_avg_ua();
	CHECK(after >= average - 1 && after <= average + 1);
	memset(regs + BMS_SW_CC_DATA0, 0xff, 5);
	CHECK(!cc_raw(&counted) && counted == -1);
}

static void set_battery_mv(int voltage_mv)
{
	model = PMIC_PM8226;
	vadc_codes[CHAN_REF_625MV] = 31000;
	vadc_codes[CHAN_REF_1250MV] = 37250;
	vadc_codes[CHAN_VBAT_SNS] = 31000 + (voltage_mv / 3 - 625) * 10;
}

static void charger_poll_after(uint32_t wait_ms)
{
	now_ms += wait_ms;
	pmic_charger_poll(50);
}

static void charger_poll_times(unsigned count)
{
	while (count--)
		charger_poll_after(EOC_PERIOD_MS);
}

static void set_cable(bool present)
{
	regs[SMBB_USB + SMBB_RT_STS] = present ? USB_RT_VALID : 0;
}

/* The charger before its setup, with a cable in and a full cell. */
static void reset_charger(void)
{
	memset(regs, 0, sizeof regs);
	fail_addr = fail_write_addr = fail_after = 0;
	fail_vadc_channel = fail_iadc_channel = -1;
	inhibited = limits_set = paths_set = usb_set = charge_set = charge_wanted = false;
	usb_present = fast_on = chg_done = chg_failed = resuming = eoc_active = false;
	arb_wait = done_wait = have_trim_center = false;
	vbatdet_pending = bypass_pending = release_pending = therm_bias_missing = false;
	vddmax_mv = ibatmax_ma = 0;
	eoc_count = vbat_low_count = unlimited_charging = 0;
	set_battery_mv(4350);
	iadc_codes[IADC_CH_GAIN] = 30000;
	iadc_codes[IADC_CH_EXT_OFFSET] = 25000;
	iadc_codes[IADC_CH_EXT_RSENSE] = 25010;
	regs[SMBB_CHGR + SMBB_RT_STS] = CHGR_RT_FAST;
	regs[SMBB_BAT_IF + SMBB_RT_STS] = BAT_IF_RT_FET_ON | BAT_IF_RT_TEMP_OK | BAT_IF_RT_PRESENT;
	regs[SMBB_BUCK + SMBB_RT_STS] = BUCK_RT_VDD_LOOP;
	regs[BUCK_CTRL_TRIM1] = 0x75;
	set_cable(true);
}

static void start_charging(void)
{
	reset_charger();
	pmic_charger_configure();
	charger_poll_times(1);
	CHECK(usb_present && fast_on && eoc_active && (regs[CHGR_CHG_CTRL] & CHG_EN));
}

static void test_charger_trim(void)
{
	reset_charger();
	fail_addr = BUCK_CTRL_TRIM1;
	pmic_charger_configure();
	CHECK(regs[BUCK_CTRL_TRIM1] == 0x75 && regs[CHGR_VDD_MAX] == (4350 - 3240) / 10);
	fail_addr = 0;
	vddmax_set(0);
	CHECK(regs[BUCK_CTRL_TRIM1] == 0x75 && trim_center == 7);
}

static void test_trim_after_failures(void)
{
	for (int i = 0; i < 3; i++) {
		start_charging();
		set_battery_mv(4330);
		have_trim_center = i > 0;
		*(i == 2 ? &fail_write_addr : &fail_addr) = BUCK_CTRL_TRIM1;
		charger_poll_times(5);
		CHECK(regs[BUCK_CTRL_TRIM1] == 0x75);
		fail_addr = fail_write_addr = 0;
		charger_poll_times(1);
		CHECKF(regs[BUCK_CTRL_TRIM1] == 0x95, "trim %02x", regs[BUCK_CTRL_TRIM1]);
	}
}

static void test_cable_status(void)
{
	reset_charger();
	set_cable(false);
	CHECK(!vbus_is_present());
	fail_addr = SMBB_USB + SMBB_RT_STS;
	CHECK(!vbus_is_present());
	fail_addr = 0;
	set_cable(true);
	CHECK(vbus_is_present());
	fail_addr = SMBB_USB + SMBB_RT_STS;
	CHECK(vbus_is_present());
}

static void test_charger_status(void)
{
	static const uint32_t states[] = { SMBB_CHGR + SMBB_RT_STS, SMBB_BAT_IF + SMBB_RT_STS,
					   SMBB_USB + SMBB_RT_STS };
	start_charging();
	CHECK(vbus_is_present() && pmic_is_charging());
	for (unsigned i = 0; i < ARRAY_SIZE(states); i++) {
		fail_addr = states[i];
		charger_poll_times(1);
		CHECK(usb_present && fast_on && eoc_active && regs[USB_IMAX] == USB_WALL_MA / 100);
		CHECK(vbus_is_present() && pmic_is_charging() &&
		      pmic_read_battery_status() == BAT_CHARGING);
	}
}

/* Neither ends the charge nor raises its voltage on a failed reading. */
static void test_end_of_charge(void)
{
	start_charging();
	eoc_count = 0;
	int32_t delta_before = vddmax_delta_mv;
	fail_vadc_channel = CHAN_VBAT_SNS;
	charger_poll_times(2 * EOC_COUNT);
	CHECK(vddmax_delta_mv == delta_before && eoc_active && !eoc_count && !chg_done);
	fail_vadc_channel = -1;
	fail_iadc_channel = IADC_CH_GAIN;
	charger_poll_times(2 * EOC_COUNT);
	CHECK(eoc_active && !eoc_count && !chg_done);
	fail_iadc_channel = -1;
	fail_addr = SMBB_BUCK + SMBB_RT_STS;
	charger_poll_times(2 * EOC_COUNT);
	CHECK(eoc_active && !eoc_count && !chg_done);
	fail_addr = 0;
	for (int i = 0; i < 2 * EOC_COUNT && !chg_done; i++)
		charger_poll_times(1);
	CHECK(chg_done && !(regs[CHGR_CHG_CTRL] & CHG_EN));
}

static void check_charge_ends(void)
{
	eoc_count = 0;
	for (int i = 0; i < 2 * EOC_COUNT && !chg_done; i++)
		charger_poll_times(1);
	CHECK(chg_done && !(regs[CHGR_CHG_CTRL] & CHG_EN));
}

static void test_end_of_charge_without_presence(void)
{
	reset_charger();
	fail_addr = BAT_IF_PRES_STATUS;
	pmic_charger_configure();
	check_charge_ends();

	start_charging();
	fail_addr = BAT_IF_PRES_STATUS;
	regs[SMBB_USB + SMBB_RT_STS] |= USB_RT_CHG_GONE;
	charger_poll_after(1000);
	CHECK(arb_wait && !(regs[CHGR_CHG_CTRL] & CHG_EN));
	set_cable(true);
	check_charge_ends();
	CHECK(release_pending);
}

static void test_end_of_charge_without_bypass(void)
{
	const uint8_t resume_code = (4350 - RESUME_DELTA_MV - 3240) / 20,
		      raised_code = (4350 + RESUME_DELTA_MV - 3240) / 20;
	reset_charger();
	fail_write_addr = CHGR_COMP_OVR1;
	pmic_charger_configure();
	check_charge_ends();
	CHECK(!fast_on && regs[CHGR_VBAT_DET] == resume_code);

	regs[SMBB_CHGR + SMBB_RT_STS] = 0;
	charger_poll_times(2);
	CHECK(resuming && regs[CHGR_VBAT_DET] == raised_code && (regs[CHGR_CHG_CTRL] & CHG_EN));
	regs[SMBB_CHGR + SMBB_RT_STS] = CHGR_RT_FAST;
	charger_poll_after(1000);
	CHECK(!resuming && fast_on && eoc_active && !chg_done);
	CHECK(regs[CHGR_VBAT_DET] == resume_code);
	check_charge_ends();
}

static void test_resume_by_voltage(void)
{
	start_charging();
	check_charge_ends();
	regs[SMBB_CHGR + SMBB_RT_STS] = 0;
	for (int i = 0; i < 5; i++) {
		now_ms += EOC_PERIOD_MS;
		pmic_charger_poll(100);
	}
	CHECK(!resuming && chg_done && (regs[CHGR_CHG_CTRL] & CHG_EN));
	CHECK(regs[CHGR_VBAT_DET] == (4350 - RESUME_DELTA_MV - 3240) / 20);
	regs[SMBB_CHGR + SMBB_RT_STS] = CHGR_RT_FAST;
	now_ms += 1000;
	pmic_charger_poll(100);
	CHECK(fast_on && eoc_active && !chg_done);
}

static void test_charge_enable(void)
{
	start_charging();
	fail_addr = CHGR_CHG_CTRL;
	pmic_charger_inhibit(true);
	CHECK(!(regs[CHGR_CHG_CTRL] & CHG_EN));
	pmic_charger_inhibit(false);
	CHECK(!(regs[CHGR_CHG_CTRL] & CHG_EN));
	fail_addr = 0;
	charger_poll_after(1000);
	CHECK(regs[CHGR_CHG_CTRL] & CHG_EN);

	fail_write_addr = CHGR_CHG_CTRL;
	pmic_charger_inhibit(true);
	CHECK(regs[CHGR_CHG_CTRL] & CHG_EN);
	fail_write_addr = 0;
	charger_poll_after(1000);
	CHECK(!(regs[CHGR_CHG_CTRL] & CHG_EN));
}

static void test_register_update(void)
{
	reset_charger();
	regs[USB_OVP_CTL] = 0xa4;
	fail_addr = USB_OVP_CTL;
	CHECK(smbb_update(USB_OVP_CTL, 0x03, 0x03) == -EIO);
	CHECK(smbb_update_secure(USB_OVP_CTL, 0x03, 0x03) == -EIO);
	CHECK(regs[USB_OVP_CTL] == 0xa4);
	fail_addr = 0;
	fail_write_addr = SMBB_USB + SMBB_SEC_ACCESS;
	CHECK(smbb_update_secure(USB_OVP_CTL, 0x03, 0x03) == -EIO && regs[USB_OVP_CTL] == 0xa4);
	fail_write_addr = USB_OVP_CTL;
	CHECK(smbb_update(USB_OVP_CTL, 0x03, 0x03) == -EIO && regs[USB_OVP_CTL] == 0xa4);
	fail_write_addr = 0;
	CHECK(!smbb_update(USB_OVP_CTL, 0x03, 0x03) && regs[USB_OVP_CTL] == 0xa7);
}

static void test_full_mask_update(void)
{
	reset_charger();
	fail_addr = CHGR_COMP_OVR1;
	vbatdet_set_bypass(true);
	CHECK(!bypass_pending && regs[CHGR_COMP_OVR1] == 1);
	vbatdet_set_bypass(false);
	CHECK(!bypass_pending && !regs[CHGR_COMP_OVR1]);
}

static void test_bypass_retry(void)
{
	start_charging();
	CHECK(regs[CHGR_COMP_OVR1] == 1);
	fail_write_addr = CHGR_COMP_OVR1;
	regs[SMBB_CHGR + SMBB_RT_STS] = 0;
	charger_poll_after(1000);
	CHECK(regs[CHGR_COMP_OVR1] == 1);
	fail_write_addr = 0;
	charger_poll_after(1000);
	CHECK(!regs[CHGR_COMP_OVR1] && !fast_on);
}

static void test_vbatdet_retry(void)
{
	reset_charger();
	fail_write_addr = CHGR_VBAT_DET;
	pmic_charger_configure();
	CHECK(!regs[CHGR_VBAT_DET]);
	charger_poll_after(1000);
	charger_poll_after(1000);
	CHECK(!regs[CHGR_VBAT_DET]);
	fail_write_addr = 0;
	charger_poll_after(1000);
	CHECK(regs[CHGR_VBAT_DET] == (4350 - RESUME_DELTA_MV - 3240) / 20);

	fail_write_addr = CHGR_VBAT_DET;
	pmic_charger_limits(4200, 100);
	CHECK(regs[CHGR_VBAT_DET] == (4350 - RESUME_DELTA_MV - 3240) / 20);
	fail_write_addr = 0;
	charger_poll_after(1000);
	CHECK(regs[CHGR_VBAT_DET] == (4200 - RESUME_DELTA_MV - 3240) / 20);
}

static void test_therm_bias_retry(void)
{
	reset_charger();
	CHECK(pmic_has_therm_bias());
	for (int i = 0; i < 2; i++) {
		reset_charger();
		*(i ? &fail_write_addr : &fail_addr) = BAT_IF_VREF_THM_CTRL;
		pmic_charger_configure();
		charger_poll_after(1000);
		CHECK(!pmic_has_therm_bias() && !regs[BAT_IF_VREF_THM_CTRL]);
		fail_addr = fail_write_addr = 0;
		charger_poll_after(1000);
		CHECK(pmic_has_therm_bias() && regs[BAT_IF_VREF_THM_CTRL] == 0xc0);
	}
	/* Once on, a later failure does not turn it off. */
	paths_set = false;
	fail_addr = BAT_IF_VREF_THM_CTRL;
	charger_poll_after(1000);
	CHECK(!paths_set && pmic_has_therm_bias());
}

static void test_no_resume_without_limits(void)
{
	reset_charger();
	regs[SMBB_CHGR + SMBB_RT_STS] = 0;
	fail_addr = CHGR_IBAT_SAFE;
	pmic_charger_configure();
	charger_poll_times(5);
	CHECK(!resuming);
	fail_addr = 0;
	charger_poll_times(1);
	CHECK(resuming && (regs[CHGR_CHG_CTRL] & CHG_EN));
}

static void check_limits(void)
{
	CHECK(regs[CHGR_IBAT_SAFE] == 6 && regs[CHGR_IBAT_MAX] == 6 && regs[CHGR_VIN_MIN] == 0x12);
	CHECK(regs[CHGR_VDD_SAFE] == 113 && regs[CHGR_VDD_MAX] == 111);
	CHECK(regs[CHGR_TCHG_MAX] == TCHG_MINS / 4 - 1 && regs[CHGR_TCHG_MAX_EN] == BIT(7));
	CHECK((regs[CHGR_CHG_CTRL] & CHG_EN) && !unlimited_charging);
}

static void test_limits_retry(void)
{
	static const uint32_t limits[] = { CHGR_VIN_MIN,  CHGR_IBAT_MAX,    CHGR_IBAT_SAFE,
					   CHGR_TCHG_MAX, CHGR_TCHG_MAX_EN, CHGR_VDD_SAFE,
					   CHGR_VDD_MAX };
	for (unsigned i = 0; i < 2 * ARRAY_SIZE(limits); i++) {
		uint32_t addr = limits[i / 2];
		bool write_fails = i % 2;
		if (!write_fails && (addr == CHGR_VDD_SAFE || addr == CHGR_VDD_MAX))
			continue;
		reset_charger();
		regs[CHGR_CHG_CTRL] = CHG_EN;
		*(write_fails ? &fail_write_addr : &fail_addr) = addr;
		pmic_charger_configure();
		CHECKF(!(regs[CHGR_CHG_CTRL] & CHG_EN), "charging without %04x", addr);
		charger_poll_times(5);
		CHECKF(!(regs[CHGR_CHG_CTRL] & CHG_EN), "charging without %04x", addr);
		fail_addr = fail_write_addr = 0;
		charger_poll_after(1000);
		check_limits();
	}
}

/* The safety timer's second write is the one that fails. */
static void test_safety_timer_retry(void)
{
	reset_charger();
	fail_addr = CHGR_TCHG_MAX_EN;
	fail_after = 1;
	pmic_charger_configure();
	CHECK(!(regs[CHGR_TCHG_MAX_EN] & BIT(7)) && !(regs[CHGR_CHG_CTRL] & CHG_EN));
	fail_addr = 0;
	charger_poll_after(1000);
	check_limits();
}

static void test_limits_retry_inhibited(void)
{
	reset_charger();
	fail_addr = CHGR_IBAT_SAFE;
	pmic_charger_inhibit(true);
	pmic_charger_configure();
	fail_addr = 0;
	charger_poll_after(1000);
	CHECK(limits_set && !(regs[CHGR_CHG_CTRL] & CHG_EN));
	pmic_charger_inhibit(false);
	check_limits();
}

static void test_changed_limits_retry(void)
{
	start_charging();
	fail_addr = CHGR_IBAT_MAX;
	pmic_charger_limits(4200, 100);
	CHECK(regs[CHGR_IBAT_MAX] == 6 && !(regs[CHGR_CHG_CTRL] & CHG_EN));
	fail_addr = 0;
	charger_poll_after(1000);
	CHECK(regs[CHGR_IBAT_MAX] == 2 && regs[CHGR_VDD_MAX] == 96);
	CHECK(regs[CHGR_CHG_CTRL] & CHG_EN);
}

static void test_paths_retry(void)
{
	reset_charger();
	fail_addr = USB_OVP_CTL;
	pmic_charger_configure();
	CHECK(!regs[USB_OVP_CTL] && (regs[CHGR_CHG_CTRL] & CHG_EN));
	fail_addr = 0;
	charger_poll_after(1000);
	CHECK(regs[USB_OVP_CTL] == 0x03 && paths_set);
}

static void test_cable_change_retry(void)
{
	start_charging();
	CHECK(!(regs[BAT_IF_BATFET_CTRL4] & 0xc0));
	fail_addr = BAT_IF_BATFET_CTRL4;
	set_cable(false);
	charger_poll_after(1000);
	CHECK(!usb_present && !regs[USB_IMAX] && !(regs[BAT_IF_BATFET_CTRL4] & 0xc0));
	fail_addr = 0;
	charger_poll_after(1000);
	CHECK((regs[BAT_IF_BATFET_CTRL4] & 0xc0) == 0x40);

	fail_write_addr = BAT_IF_BATFET_CTRL4;
	set_cable(true);
	charger_poll_after(1000);
	CHECK(usb_present && (regs[BAT_IF_BATFET_CTRL4] & 0xc0) == 0x40);
	uint32_t eoc_before = eoc_t;
	fail_write_addr = 0;
	charger_poll_after(1000);
	CHECK(!(regs[BAT_IF_BATFET_CTRL4] & 0xc0) && eoc_t == eoc_before);
}

static void test_run_on_battery_retry(void)
{
	start_charging();
	regs[BAT_IF_PRES_STATUS] = BIT(7);
	regs[SMBB_USB + SMBB_RT_STS] |= USB_RT_CHG_GONE;
	charger_poll_after(1000);
	CHECK(regs[CHGR_CHG_CTRL] == CHG_ON_BAT_FORCE);
	set_cable(true);
	fail_addr = BAT_IF_PRES_STATUS;
	charger_poll_after(1000);
	CHECK((regs[CHGR_CHG_CTRL] & CHG_ON_BAT_FORCE) && release_pending && !arb_wait);
	fail_addr = 0;
	charger_poll_after(1000);
	CHECK(regs[CHGR_CHG_CTRL] == CHG_EN && !release_pending);
}

static void drop_input(void)
{
	regs[SMBB_USB + SMBB_RT_STS] |= USB_RT_CHG_GONE;
	regs[SMBB_CHGR + SMBB_RT_STS] = 0;
	charger_poll_after(1000);
	CHECK(!(regs[CHGR_CHG_CTRL] & CHG_EN));
	set_cable(true);
	regs[SMBB_CHGR + SMBB_RT_STS] = CHGR_RT_FAST;
	charger_poll_after(1000);
	CHECK(regs[CHGR_CHG_CTRL] & CHG_EN);
}

static void replug_cable(void)
{
	set_cable(false);
	charger_poll_after(1000);
	CHECK(!regs[USB_IMAX]);
	set_cable(true);
	charger_poll_after(1000);
	CHECK(regs[USB_IMAX] == 5);
}

static void test_input_limit(void)
{
	static const uint8_t lower[] = { 4, 3, 2, 1, 1 };
	start_charging();
	CHECK(regs[USB_IMAX] == 5);
	for (unsigned i = 0; i < ARRAY_SIZE(lower); i++) {
		drop_input();
		CHECKF(regs[USB_IMAX] == lower[i], "limit %u after drop %u", regs[USB_IMAX], i);
	}
	charger_poll_times(5);
	CHECK(regs[USB_IMAX] == 1);
	replug_cable();
	drop_input();
	CHECK(regs[USB_IMAX] == 4);
	pmic_charger_configure();
	CHECK(regs[USB_IMAX] == 5);
}

static void test_input_limit_held(void)
{
	static const uint8_t held[] = { 4, 4, 3, 3, 2, 2, 1, 1, 1, 1 };
	start_charging();
	regs[SMBB_USB + SMBB_RT_STS] |= USB_RT_CHG_GONE;
	for (unsigned i = 0; i < ARRAY_SIZE(held); i++) {
		charger_poll_after(1000);
		CHECKF(regs[USB_IMAX] == held[i], "limit %u after poll %u", regs[USB_IMAX], i);
	}
}

static void test_end_of_charge_after_drops(void)
{
	start_charging();
	for (int i = 0; i < 2 * EOC_COUNT; i++) {
		drop_input();
		charger_poll_times(1);
		CHECK(!chg_done);
	}
	check_charge_ends();
	CHECK(regs[USB_IMAX] == 1);
}

static void test_input_limit_unplug(void)
{
	start_charging();
	/* Going out, the cable can read as valid for one more poll. */
	regs[SMBB_USB + SMBB_RT_STS] |= USB_RT_CHG_GONE;
	charger_poll_after(1000);
	replug_cable();

	regs[SMBB_USB + SMBB_RT_STS] = USB_RT_CHG_GONE;
	charger_poll_after(1000);
	CHECK(!usb_present && !regs[USB_IMAX]);
	regs[SMBB_USB + SMBB_RT_STS] |= USB_RT_VALID;
	charger_poll_after(1000);
	CHECK(regs[USB_IMAX] == 5);
	charger_poll_after(1000);
	CHECK(regs[USB_IMAX] == 5);
	charger_poll_after(1000);
	CHECK(regs[USB_IMAX] == 4);
}

static void test_input_limit_retry(void)
{
	start_charging();
	fail_write_addr = USB_IMAX;
	drop_input();
	CHECK(regs[USB_IMAX] == 5 && !usb_set);
	fail_write_addr = 0;
	charger_poll_after(1000);
	CHECK(regs[USB_IMAX] == 4 && usb_set);
}

int main(void)
{
	test_rtc();
	test_rtc_second_boundary();
	test_current();
	test_average();
	test_charger_trim();
	test_trim_after_failures();
	test_cable_status();
	test_charger_status();
	test_end_of_charge();
	test_end_of_charge_without_presence();
	test_end_of_charge_without_bypass();
	test_resume_by_voltage();
	test_charge_enable();
	test_register_update();
	test_full_mask_update();
	test_bypass_retry();
	test_vbatdet_retry();
	test_therm_bias_retry();
	test_no_resume_without_limits();
	test_limits_retry();
	test_safety_timer_retry();
	test_limits_retry_inhibited();
	test_changed_limits_retry();
	test_paths_retry();
	test_cable_change_retry();
	test_run_on_battery_retry();
	test_input_limit();
	test_input_limit_held();
	test_end_of_charge_after_drops();
	test_input_limit_unplug();
	test_input_limit_retry();
	if (!failures)
		printf("pmic: ok\n");
	return failures ? 1 : 0;
}
