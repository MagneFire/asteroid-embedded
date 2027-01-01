/* The PM660 gauge's decoding, OPPO's temperature zones, the charger's
 * register codes, and the driver on faked SPMI registers. */
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "board/board.h"
#include "bt/bt.h"
#include "soc/qcom/battery_pm660.c"
#include "check.h"

const struct touch_driver touch_tma525, touch_raydium;
const struct motor_driver motor_aw8624, motor_pm660_erm;
const struct hub_driver hub_snshub, hub_bg;
const struct light_driver light_snshub, light_bg;
const struct crown_driver crown_bg;
const struct bt_driver bt_qca;

static const struct pm660_policy oppo = {
	.zone_count = 8,
	.zone_top = { 0, 70, 120, 170, 413, 425, 430, 530 },
	.float_mv = { 4435, 4435, 4435, 4435, 4435, 4435, 4435, 4135 },
	.recharge_mv = { 4335, 4235, 4235, 4235, 4335, 4335, 4335, 4035 },
	.computer_ma = 500,
	.float_charger_ma = 1000,
	.unknown_ma = 500,
};
static const struct pm660_cell cell_46 = {
	.name = "46",
	.policy = &oppo,
	.mah = 435,
	.fcc_max_ma = 875,
	.icl_ma = 1500,
	.zone_ma = { 0, 175, 250, 375, 875, 425, 425, 100 },
	.therm_coeffs = { 0xa1, 0x50, 0xff },
};
static const struct pm660_cell cell_41 = {
	.name = "41",
	.policy = &oppo,
	.mah = 300,
	.fcc_max_ma = 425,
	.icl_ma = 1500,
	.zone_ma = { 0, 75, 125, 275, 400, 75, 75, 75 },
	.therm_coeffs = { 0x9d, 0x50, 0xff },
};

static struct board test_board = { .gauge = { .pm660_cell = &cell_46 } };
const struct board *board = &test_board;

static uint8_t regs[0x10000];
static uint32_t now, stuck_reg, enable_writes;
static bool vbus_on, spmi_broken;
static unsigned power_off_arm_calls, reboot_calls;
static jmp_buf reboot_env;
/* Words of the gauge's SRAM, read through IMA when sram_words is set. */
static uint32_t sram[128];
static bool sram_words;
/* The IACS clear sequence's dummy read clears the IMA errors, unless stuck;
 * SOC_READY comes back on the given read after a restart. */
static bool ima_stuck;
static unsigned soc_ready_in;
/* SRAM writes that reached a word, and gauge restarts. */
static unsigned sram_writes, restarts;

uint32_t time_ms(void)
{
	return now;
}

void delay_us(uint32_t us)
{
	(void)us;
}

static unsigned said;

static void say_count(const char *fmt, ...)
{
	(void)fmt;
	said++;
}

int spmi_read(uint32_t addr, uint8_t *buf, unsigned n)
{
	if (spmi_broken || n == 0 || n > 8)
		return -1;
	for (unsigned i = 0; i < n; i++) {
		uint32_t a = (addr + i) & 0xffff;
		if (a == FG_IMA_RD_DATA3 && (regs[FG_IMA_CFG] & IACS_CLR) && !ima_stuck)
			regs[FG_IMA_EXP_STS] = regs[FG_IMA_HW_STS] = 0;
		if (a == FG_SOC_INT_RT && soc_ready_in && !--soc_ready_in) {
			regs[a] |= SOC_READY;
			regs[FG_MONOTONIC_SOC] = regs[FG_MONOTONIC_SOC + 1] = 200;
		}
		buf[i] = regs[a];
		if (sram_words && a >= FG_IMA_RD_DATA && a < FG_IMA_RD_DATA + 4)
			buf[i] = (uint8_t)(sram[regs[FG_IMA_ADDR] & 0x7f] >>
					   (8 * (a - FG_IMA_RD_DATA)));
	}
	return 0;
}

int spmi_write(uint32_t addr, const uint8_t *buf, unsigned n)
{
	if (spmi_broken || n == 0 || n > 8)
		return -1;
	for (unsigned i = 0; i < n; i++) {
		uint32_t a = (addr + i) & 0xffff;
		CHECK((a & 0xff) < 0xa0);
		if (a == CHGR_ENABLE_CMD)
			enable_writes = enable_writes << 4 | (buf[i] + 1u);
		if (a == FG_SOC_RESTART && (buf[i] & RESTART_GO) && !(regs[a] & RESTART_GO)) {
			regs[FG_SOC_INT_RT] &= (uint8_t)~SOC_READY;
			restarts++;
		}
		if (a != stuck_reg)
			regs[a] = buf[i];
		if (sram_words && a == FG_IMA_WR_DATA3 && (regs[FG_IMA_CTL] & IMA_WR_EN) &&
		    (regs[FG_MEM_INTF_CFG] & MEM_ACCESS_REQ)) {
			uint32_t *w = &sram[regs[FG_IMA_ADDR] & 0x7f];
			for (unsigned b = 0; b < 4; b++)
				if (regs[FG_IMA_BYTE_EN] & BIT(b))
					*w = (*w & ~(0xffu << (8 * b))) |
					     (uint32_t)regs[FG_IMA_WR_DATA0 + b] << (8 * b);
			sram_writes++;
		}
	}
	return 0;
}

uint8_t pmic_read(uint32_t addr)
{
	uint8_t v = 0;
	spmi_read(addr, &v, 1);
	return v;
}

bool pmic_is_pm660(void)
{
	return true;
}

bool vbus_is_present(void)
{
	return vbus_on;
}

void vbus_irq_init(void)
{
}

bool vbus_take_irq(void)
{
	return false;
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

static void set16(uint32_t reg, int v)
{
	regs[reg] = (uint8_t)v;
	regs[reg + 1] = (uint8_t)(v >> 8);
}

static void set_soc(uint8_t raw)
{
	regs[FG_MONOTONIC_SOC] = regs[FG_MONOTONIC_SOC + 1] = raw;
}

/* Quarter kelvins for tenths of a degree, rounded up as the decoding truncates. */
static void set_temp(int decidegrees)
{
	set16(FG_BATT_TEMP, (decidegrees * 100 + 273150 + 249) / 250);
}

static void set_mv(uint32_t mv)
{
	set16(FG_VBATT, (int)(((uint64_t)mv * 1000000 + 122069) / 122070));
}

static void step(uint32_t ms)
{
	now += ms;
	pm660_poll();
}

static bool charge_enabled(void)
{
	return regs[CHGR_ENABLE_CMD] & CHARGE_ENABLE;
}

static void test_decoding(void)
{
	CHECK(pm660_calc_fg_mv(0x00, 0x80) == 3999);
	CHECK(pm660_calc_fg_mv(0xcd, 0x8c) == 4400);
	CHECK(pm660_calc_fg_mv(0, 0) == 0);
	/* Positive while discharging, as board.h has it. */
	CHECK(pm660_calc_fg_ua(0xcd, 0x00) == 100097);
	CHECK(pm660_calc_fg_ua(0x00, 0xfc) == -499999);
	CHECK(pm660_calc_fg_ua(0xff, 0xff) == -488);
	/* Quarter kelvins, eleven bits. */
	CHECK(pm660_calc_fg_decidegrees(0xa9, 0x04) == 251);
	CHECK(pm660_calc_fg_decidegrees(0xa9, 0xfc) == 251);
	CHECK(pm660_calc_fg_decidegrees(0x44, 0x04) == -1);
	CHECK(pm660_calc_fg_decidegrees(0x00, 0x00) == -2731);
	/* OPPO's full at 248, the rest scaled to 1-99. */
	CHECK(pm660_calc_fg_percent(0) == 0);
	CHECK(pm660_calc_fg_percent(1) == 1);
	CHECK(pm660_calc_fg_percent(124) == 50);
	CHECK(pm660_calc_fg_percent(247) == 99);
	CHECK(pm660_calc_fg_percent(248) == 100);
	CHECK(pm660_calc_fg_percent(255) == 100);
	for (unsigned raw = 1; raw < 255; raw++)
		CHECK(pm660_calc_fg_percent((uint8_t)raw) >=
		      pm660_calc_fg_percent((uint8_t)(raw - 1)));
}

static void test_codes(void)
{
	CHECK(pm660_calc_fcc_code(875) == 35 && pm660_calc_fcc_ma(35) == 875);
	CHECK(pm660_calc_fcc_code(425) == 17 && pm660_calc_fcc_code(100) == 4);
	CHECK(pm660_calc_fcc_code(874) == 34);
	CHECK(pm660_calc_fcc_code(9000) == 180);
	/* 4435 mV is between steps: 4432.5 mV, never above. */
	CHECK(pm660_calc_fv_code(4435) == 126 && pm660_calc_fv_mv(126) == 4432);
	CHECK(pm660_calc_fv_code(4135) == 86 && pm660_calc_fv_mv(86) == 4132);
	CHECK(pm660_calc_fv_code(3000) == 0 && pm660_calc_fv_code(6000) == 191);
	for (unsigned mv = 3500; mv <= 4900; mv++)
		CHECK(pm660_calc_fv_mv(pm660_calc_fv_code((uint16_t)mv)) <= mv &&
		      pm660_calc_fv_mv(pm660_calc_fv_code((uint16_t)mv)) + 8 > mv);
	/* qcom,fg-recharge-voltage and OPPO's, truncated as the vendor's. */
	CHECK(pm660_calc_fg_thr_code(4250) == 144 && pm660_calc_fg_thr_code(4335) == 149);
	CHECK(pm660_calc_fg_thr_code(4035) == 130 && pm660_calc_fg_thr_code(4435) == 155);
	CHECK(pm660_calc_fg_thr_code(1000) == 0 && pm660_calc_fg_thr_code(9000) == 0xff);
	CHECK(pm660_calc_icl_code(1500) == 60 && pm660_calc_icl_ma(60) == 1500);
	CHECK(pm660_calc_icl_code(9999) == 192);
	/* A computer, nothing found yet, a wall charger, a CDP, a QC charger
	 * and a float, as OPPO's smb-lib votes them. */
	CHECK(pm660_calc_usb_icl_ma(&cell_46, 0x01) == 500 &&
	      pm660_calc_usb_icl_ma(&cell_46, 0) == 500);
	CHECK(pm660_calc_usb_icl_ma(&cell_46, 0x08) == 1500 &&
	      pm660_calc_usb_icl_ma(&cell_46, 0x04) == 1500);
	CHECK(pm660_calc_usb_icl_ma(&cell_46, 0x20) == 1500);
	CHECK(pm660_calc_usb_icl_ma(&cell_46, 0x10) == 1000);
	CHECK(pm660_calc_usb_icl_ma(&cell_46, 0x80 | 0x01) == 500);

	CHECK(pm660_chg_is_charging(0) && pm660_chg_is_charging(2) && pm660_chg_is_charging(4));
	CHECK(!pm660_chg_is_charging(5) && !pm660_chg_is_charging(6) && !pm660_chg_is_charging(7));
	CHECK(pm660_chg_is_charging(0x82) && !strcmp(pm660_chg_state(0x82), "fast"));
	CHECK(pm660_chg_is_done(5) && pm660_chg_is_done(0x45) && !pm660_chg_is_done(4));
	CHECK(!strcmp(pm660_chg_state(7), "disabled"));
}

static void limits_at(const struct pm660_cell *c, int t, bool charge, unsigned ma,
		      unsigned float_mv, unsigned recharge_mv, int line)
{
	struct pm660_limits l;
	pm660_limits(c, t, &l);
	if (l.charge != charge || (charge && (l.charge_ma != ma || l.float_mv != float_mv ||
					      l.recharge_mv != recharge_mv))) {
		printf("%s:%d: %d: %u %u %u %u\n", __FILE__, line, t, l.charge, l.charge_ma,
		       l.float_mv, l.recharge_mv);
		failures++;
	}
}

#define LIMITS(c, t, ...) limits_at(c, t, __VA_ARGS__, __LINE__)

static void test_zones(void)
{
	LIMITS(&cell_46, -100, false, 0, 0, 0);
	LIMITS(&cell_46, 0, false, 0, 0, 0);
	LIMITS(&cell_46, 1, true, 175, 4435, 4235);
	LIMITS(&cell_46, 70, true, 175, 4435, 4235);
	LIMITS(&cell_46, 71, true, 250, 4435, 4235);
	LIMITS(&cell_46, 120, true, 250, 4435, 4235);
	LIMITS(&cell_46, 170, true, 375, 4435, 4235);
	LIMITS(&cell_46, 171, true, 875, 4435, 4335);
	LIMITS(&cell_46, 413, true, 875, 4435, 4335);
	LIMITS(&cell_46, 414, true, 425, 4435, 4335);
	LIMITS(&cell_46, 430, true, 425, 4435, 4335);
	LIMITS(&cell_46, 431, true, 100, 4135, 4035);
	LIMITS(&cell_46, 530, true, 100, 4135, 4035);
	LIMITS(&cell_46, 531, false, 0, 0, 0);
	LIMITS(&cell_46, 800, false, 0, 0, 0);
	LIMITS(&cell_41, 250, true, 400, 4435, 4335);
	LIMITS(&cell_41, 50, true, 75, 4435, 4235);
	LIMITS(&cell_41, 500, true, 75, 4135, 4035);

	/* Never past the cell's limits, whatever the table says. */
	static const struct pm660_cell greedy = { .policy = &oppo,
						  .fcc_max_ma = 300,
						  .zone_ma = { 900, 900, 900, 900, 900, 900, 900,
							       900 } };
	LIMITS(&greedy, 250, true, 300, 4435, 4335);
	LIMITS(&greedy, -50, false, 0, 0, 0);
	const struct pm660_cell *cells[] = { &cell_46, &cell_41, &greedy };
	for (unsigned i = 0; i < 3; i++)
		for (int t = -400; t <= 900; t++) {
			struct pm660_limits l;
			pm660_limits(cells[i], t, &l);
			CHECK(l.charge_ma <= cells[i]->fcc_max_ma && l.float_mv <= 4435);
			CHECK(!l.charge || (t > 0 && t <= 530 && l.charge_ma));
		}
}

/* Every temperature and every APSD result for the OPPO Watch's own cells,
 * against its limits written out. */
static void test_beluga_limits(void)
{
	static const uint16_t zone_46[] = { 0, 175, 250, 375, 875, 425, 425, 100 },
			      zone_41[] = { 0, 75, 125, 275, 400, 75, 75, 75 };
	const struct pm660_cell *cells[] = { board_beluga.gauge.pm660_cell,
					     board_beluga_41.gauge.pm660_cell };
	for (unsigned i = 0; i < 2; i++) {
		const uint16_t *zone_ma = i ? zone_41 : zone_46;
		for (int temp = -400; temp <= 900; temp++) {
			unsigned zone = temp <= 0   ? 0 :
					temp <= 70  ? 1 :
					temp <= 120 ? 2 :
					temp <= 170 ? 3 :
					temp <= 413 ? 4 :
					temp <= 425 ? 5 :
					temp <= 430 ? 6 :
					temp <= 530 ? 7 :
						      0;
			struct pm660_limits got;
			pm660_limits(cells[i], temp, &got);
			CHECK(got.charge == (zone != 0) && got.charge_ma == zone_ma[zone]);
			CHECK(got.float_mv == (zone == 7 ? 4135 : 4435));
			CHECK(got.recharge_mv == (zone == 7         ? 4035 :
						  zone && zone <= 3 ? 4235 :
								      4335));
		}
		for (unsigned apsd = 0; apsd <= 0xff; apsd++)
			CHECK(pm660_calc_usb_icl_ma(cells[i], (uint8_t)apsd) ==
			      (apsd & 0x6e ? 1500 :
			       apsd & 0x10 ? 1000 :
					     500));
	}
}

static void test_hoki_limits(void)
{
	const struct pm660_cell *cell_hoki = board_hoki.gauge.pm660_cell;
	LIMITS(cell_hoki, -100, false, 0, 0, 0);
	LIMITS(cell_hoki, 19, false, 0, 0, 0);
	LIMITS(cell_hoki, 20, false, 0, 0, 0);
	LIMITS(cell_hoki, 21, true, 150, 4450, 4350);
	LIMITS(cell_hoki, 160, true, 150, 4450, 4350);
	LIMITS(cell_hoki, 161, true, 300, 4450, 4350);
	LIMITS(cell_hoki, 250, true, 300, 4450, 4350);
	LIMITS(cell_hoki, 460, true, 300, 4450, 4350);
	LIMITS(cell_hoki, 461, true, 300, 4200, 4100);
	LIMITS(cell_hoki, 580, true, 300, 4200, 4100);
	LIMITS(cell_hoki, 581, false, 0, 0, 0);
	LIMITS(cell_hoki, 900, false, 0, 0, 0);
	/* A computer, a float charger, nothing found, then OCP, CDP, DCP and
	 * both QC versions. */
	CHECK(pm660_calc_usb_icl_ma(cell_hoki, 0x01) == 350 &&
	      pm660_calc_usb_icl_ma(cell_hoki, 0x81) == 350);
	CHECK(pm660_calc_usb_icl_ma(cell_hoki, 0x10) == 500 &&
	      pm660_calc_usb_icl_ma(cell_hoki, 0) == 500);
	static const uint8_t chargers[] = { 0x02, 0x04, 0x08, 0x28, 0x48 };
	for (unsigned i = 0; i < ARRAY_SIZE(chargers); i++)
		CHECK(pm660_calc_usb_icl_ma(cell_hoki, chargers[i]) == 800);
}

static void test_driver(void)
{
	regs[CHGR_CFG2] = 0xc0;
	regs[MISC_WD_CFG2] = 0x83;
	regs[USBIN_AICL_OPTS] = 0xaf;
	regs[FG_ESR_PULL_DN] = 0x06;
	regs[FG_IBATT_SENSING] = 0xfe;
	regs[CHGR_STATUS_1] = 2;
	set_soc(124);
	set_temp(250);
	set_mv(4000);
	set16(FG_IBATT, -1024);
	vbus_on = true;

	pm660_init();
	CHECK(ready);
	CHECK(regs[FG_THERM_C1] == 0xa1 && regs[FG_THERM_C1 + 1] == 0x50 &&
	      regs[FG_THERM_C1 + 2] == 0xff);
	CHECK(regs[MISC_WD_CFG2] == 0x03);
	/* OPPO's AICL: from the minimum, no ADC, no suspend on collapse,
	 * HDC and periodic rerun on. */
	CHECK(regs[USBIN_AICL_OPTS] == 0x57);
	/* 60 mA ESR pulses, the pull-down mode kept. */
	CHECK(regs[FG_ESR_PULL_DN] == 0x02);
	/* The external sense resistor, the other bits kept. */
	CHECK(FG_IBATT_SENSING == 0x4173 && regs[FG_IBATT_SENSING] == 0xfd);
	/* A computer's port, in high-current mode over APSD's 100 mA. */
	CHECK(regs[USBIN_ICL] == 20 && regs[USBIN_LOAD_CFG] == ICL_OVERRIDE &&
	      regs[USBIN_ICL_OPTS] == USBIN_HC_MODE && regs[CMD_APSD] == ICL_OVERRIDE_CMD);
	CHECK(regs[CHGR_CFG2] == 0);
	CHECK(regs[CHGR_FCC] == 35 && regs[CHGR_FV] == 126 && charge_enabled());
	CHECK(pm660_percent() == 50 && pm660_mv() == 4000 && pm660_ua() == -499999);
	CHECK(pm660_charging() && pm660_cable());
	CHECK(pm660_next_ms() == CABLE_POLL_MS);
	/* No IMA ready bit: the last reading stands in for the average. */
	CHECK(pm660_avg_ua() == -499999 && sram_errors);
	CHECK(pm660_status()[0]);

	/* Not before the next look is due. */
	set_temp(450);
	step(CABLE_POLL_MS - 1);
	CHECK(regs[CHGR_FCC] == 35);
	step(1);
	CHECK(regs[CHGR_FCC] == 4 && regs[CHGR_FV] == 86 && charge_enabled());
	set_temp(541);
	step(CABLE_POLL_MS);
	CHECK(!charge_enabled());
	set16(FG_BATT_TEMP, 1092);
	step(CABLE_POLL_MS);
	CHECK(!charge_enabled());
	set_temp(250);
	step(CABLE_POLL_MS);
	CHECK(regs[CHGR_FCC] == 35 && regs[CHGR_FV] == 126 && charge_enabled());

	/* A charger that took its pin back, or a reset that lost the limits, is set again. */
	regs[CHGR_CFG2] = 0x80;
	regs[CHGR_FCC] = 0xff;
	step(CABLE_POLL_MS);
	CHECK(regs[CHGR_CFG2] == 0 && regs[CHGR_FCC] == 35);

	/* A wall charger found later gets its own limit, and one that
	 * lost the override has it set again. */
	regs[USBIN_APSD] = 0x08;
	regs[USBIN_LOAD_CFG] = 0;
	regs[USBIN_ICL_OPTS] = 0x02;
	regs[CMD_APSD] = 0;
	step(CABLE_POLL_MS);
	CHECK(regs[USBIN_ICL] == 60 && regs[USBIN_LOAD_CFG] == ICL_OVERRIDE &&
	      regs[USBIN_ICL_OPTS] == (0x02 | USBIN_HC_MODE) && regs[CMD_APSD] == ICL_OVERRIDE_CMD);
	regs[USBIN_APSD] = 0;

	/* A limit that does not take stops the charge. */
	stuck_reg = CHGR_FV;
	regs[CHGR_FV] = 0xbf;
	step(CABLE_POLL_MS);
	CHECK(!charge_enabled() && errors);
	stuck_reg = 0;
	step(CABLE_POLL_MS);
	CHECK(regs[CHGR_FV] == 126 && charge_enabled());

	/* No gauge reading, or the SoC and its copy apart: no charging. */
	regs[FG_MONOTONIC_SOC + 1] = 7;
	step(CABLE_POLL_MS);
	CHECK(!charge_enabled());
	set_soc(200);
	step(CABLE_POLL_MS);
	CHECK(charge_enabled() && pm660_percent() == 80);
	/* An implausible temperature too. */
	set_temp(-250);
	step(CABLE_POLL_MS);
	CHECK(!charge_enabled());
	set_temp(250);

	/* Done, then below the zone's recharge voltage: off and on again. */
	regs[CHGR_STATUS_1] = 5;
	set_mv(4400);
	step(CABLE_POLL_MS);
	CHECK(charge_enabled() && !pm660_charging());
	enable_writes = 0;
	step(CABLE_POLL_MS);
	CHECK(enable_writes == 0);
	set_mv(4300);
	step(CABLE_POLL_MS);
	CHECK(enable_writes == 0x12 && charge_enabled());
	regs[CHGR_STATUS_1] = 2;

	/* A cable change is looked at at once. */
	vbus_on = false;
	set16(FG_IBATT, 205);
	step(1);
	CHECK(!pm660_cable() && pm660_ua() == 100097);
	CHECK(pm660_next_ms() == POLL_MS);
	pm660_asleep(true);
	CHECK(pm660_next_ms() == charge_calc_empty_wait_ms(80, 100097, 435));

	/* 0% on a full cell is a latched MSOC_EMPTY, not an empty cell. */
	set_soc(0);
	set_mv(4200);
	step(pm660_next_ms());
	step(pm660_next_ms());
	step(pm660_next_ms());
	CHECK(power_off_arm_calls == 0 && empty_doubted && !empty_readings);
	CHECK(pm660_next_ms() == POLL_MS);

	/* Empty twice without a cable near the cell's own empty voltage powers off. */
	set_mv(3200);
	if (!setjmp(reboot_env)) {
		step(pm660_next_ms());
		CHECK(empty_readings == 1);
		step(pm660_next_ms());
		CHECK(!"no power off when empty");
	}
	CHECK(power_off_arm_calls == 1 && reboot_calls == 1);

	/* Hot enough to power off, charging stopped first. */
	set_soc(200);
	set_temp(601);
	vbus_on = true;
	if (!setjmp(reboot_env)) {
		step(1);
		CHECK(!"no power off when hot");
	}
	CHECK(!charge_enabled() && power_off_arm_calls == 2 && reboot_calls == 2);

	/* SPMI gone: nothing charges on what cannot be read. */
	set_temp(250);
	step(CABLE_POLL_MS);
	CHECK(charge_enabled());
	spmi_broken = true;
	step(CABLE_POLL_MS);
	spmi_broken = false;
	CHECK(!have || reading.read_t != now);
}

/* Charging stops at start, even when the bootloader left the pin in
 * charge and the first temperature allows none. */
static void test_off_at_start(void)
{
	static const int temps[] = { -250, 600 };
	for (unsigned i = 0; i < 2; i++) {
		memset(regs, 0, sizeof regs);
		ready = false;
		regs[CHGR_CFG2] = 0xc0;
		regs[CHGR_ENABLE_CMD] = CHARGE_ENABLE;
		set_soc(124);
		set_temp(temps[i]);
		set_mv(4000);
		vbus_on = true;
		test_board.gauge.pm660_cell = &cell_46;
		if (!setjmp(reboot_env))
			pm660_init();
		CHECK(!(regs[CHGR_CFG2] & CHG_EN_BY_PIN) && !charge_enabled());
	}
	/* Unreadable from the start: off all the same. */
	memset(regs, 0, sizeof regs);
	regs[CHGR_CFG2] = 0xc0;
	regs[CHGR_ENABLE_CMD] = CHARGE_ENABLE;
	regs[FG_MONOTONIC_SOC + 1] = 9;
	pm660_init();
	CHECK(!(regs[CHGR_CFG2] & CHG_EN_BY_PIN) && !charge_enabled());
	set_soc(124);
	set_temp(250);
}

static void test_temp_text(void)
{
	reading.decidegrees = -5;
	CHECK(strstr(pm660_status(), " -0.5 C"));
}

static void set_cc(int32_t cc)
{
	for (unsigned i = 0; i < 4; i++)
		regs[FG_IMA_RD_DATA + i] = (uint8_t)((uint32_t)cc >> (8 * i));
}

static void test_coulomb_counter(void)
{
	uint32_t ua_ms;
	/* 2^30 - 1 is the whole 435 mAh. */
	CHECK(pm660_calc_cc_nah(0x3fffffff, 435) == 435000000);
	CHECK(pm660_calc_cc_nah(-0x3fffffff, 435) == -435000000);
	/* 1 mAh used in an hour is 1 mA, positive while discharging. */
	int32_t mah1 = 0x3fffffff / 435;
	CHECK(pm660_calc_cc_ua(-mah1, 435, 3600000) >= 999 &&
	      pm660_calc_cc_ua(-mah1, 435, 3600000) <= 1000);
	CHECK(pm660_calc_cc_ua(mah1, 435, 3600000) <= -999);
	CHECK(pm660_calc_cc_ua(-mah1, 435, 0) == 0);

	regs[FG_IMA_OPR_STS] = IACS_RDY;
	regs[FG_IMA_EXP_STS] = 0;
	regs[FG_MEM_INTF_CFG] = 0;
	set_cc(1000000);
	pm660_avg_ua();
	set_cc(1000000 - mah1);
	now += 3600000;
	int32_t ua = pm660_avg_ua();
	CHECK(ua >= 999 && ua <= 1000);
	CHECK(!(regs[FG_MEM_INTF_CFG] & (MEM_ACCESS_REQ | IACS_SLCT)));
	/* Held by someone else: no read. */
	regs[FG_MEM_INTF_CFG] = MEM_ACCESS_REQ;
	unsigned e = sram_errors;
	pm660_avg_ua();
	CHECK(sram_errors == e + 1 && !avg_have);
	regs[FG_MEM_INTF_CFG] = 0;
	/* An IMA exception is cleared as fg-memif does and the read retried. */
	regs[FG_IMA_EXP_STS] = 0x08;
	unsigned clears = ima_clears;
	e = sram_errors;
	CHECK(read_cc(&ua) && ima_clears == clears + 1 && sram_errors == e);
	CHECK(!regs[FG_IMA_EXP_STS] && !(regs[FG_IMA_CFG] & IACS_CLR));
	CHECK(!(regs[FG_MEM_INTF_CFG] & (MEM_ACCESS_REQ | IACS_SLCT)));
	/* One that will not clear fails the read. */
	ima_stuck = true;
	regs[FG_IMA_EXP_STS] = 0x08;
	CHECK(!read_cc(&ua) && sram_errors == e + 1);
	ima_stuck = false;
	regs[FG_IMA_EXP_STS] = 0;
	/* MEM_XCP with the IMA's handshake nibbles apart: cleared at the next poll. */
	regs[FG_MEM_INT_RT] = MEM_XCP;
	regs[FG_IMA_HW_STS] = 0x12;
	regs[FG_DMA_STS] = 0x04;
	clears = ima_clears;
	polled = false;
	pm660_poll();
	CHECK(ima_clears == clears + 1 && !regs[FG_IMA_HW_STS]);
	CHECK(regs[FG_DMA_CTL] & DMA_CLEAR_LOG);
	regs[FG_MEM_INT_RT] = 0;
	regs[FG_DMA_STS] = 0;
	polled = false;
	pm660_poll();
	CHECK(ima_clears == clears + 1);

	said = 0;
	pm660_gauge_command("", say_count);
	CHECK(said == 3 && !strcmp(gauge_since, "gauge"));

	/* restart: RESTART_GO until SOC_READY drops and comes back. */
	set_soc(0);
	regs[FG_SOC_INT_RT] = SOC_READY;
	soc_ready_in = 3;
	empty_doubted = true;
	pm660_avg_ua();
	set_cc(5000);
	said = 0;
	pm660_gauge_command("restart", say_count);
	CHECK(said == 1 && !(regs[FG_SOC_RESTART] & RESTART_GO));
	CHECK(regs[FG_SOC_INT_RT] & SOC_READY);
	CHECK(pm660_percent() == pm660_calc_fg_percent(200) && !empty_doubted);
	CHECK(!strcmp(gauge_since, "restart") && gauge_t == now);
	CHECK(gauge_have && gauge_cc == 5000 && !avg_have);
	/* SOC_READY never comes back: RESTART_GO is still cleared. */
	soc_ready_in = 0;
	CHECK(!fg_restart(&ua_ms) && ua_ms == RESTART_MS);
	CHECK(!(regs[FG_SOC_RESTART] & RESTART_GO));
	regs[FG_SOC_INT_RT] = 0;
	said = 0;
	pm660_gauge_command("bogus", say_count);
	CHECK(said == 1);
}

/* As qpnp-fg-gen3's fg_get_charge_raw: CC_SOC * NOM_CAP / (2^30 - 1). */
static void test_nominal_capacity(void)
{
	regs[FG_IMA_OPR_STS] = IACS_RDY;
	regs[FG_IMA_EXP_STS] = 0;
	regs[FG_MEM_INTF_CFG] = 0;
	sram_words = true;
	/* 1 mAh into a 3450 mAh profile in a minute: 60 mA charging. */
	int32_t mah1 = 0x3fffffff / 3450;
	sram[SRAM_NOM_CAP] = 0xabcd0000 | 3450;
	read_nom_cap();
	CHECK(nom_mah == 3450 && cc_mah() == 3450);
	sram[SRAM_CC_SOC] = 5000000;
	pm660_avg_ua();
	sram[SRAM_CC_SOC] = 5000000 + mah1;
	now += 60000;
	int32_t ua = pm660_avg_ua();
	CHECK(ua <= -59990 && ua >= -60000);
	/* The same counter scaled by the cell's 435 mAh read 7.9 times low. */
	CHECK(pm660_calc_cc_ua(mah1, 435, 60000) > -7600);

	/* No profile in SRAM: the cell's capacity. */
	sram[SRAM_NOM_CAP] = 0;
	read_nom_cap();
	CHECK(nom_mah == 0 && cc_mah() == 435);
	sram[SRAM_NOM_CAP] = 0xffff;
	read_nom_cap();
	CHECK(nom_mah == 0);
	sram_words = false;
}

static uint8_t sram_byte(unsigned word, unsigned b)
{
	return (uint8_t)(sram[word] >> (8 * b));
}

static void ima_idle(void)
{
	regs[FG_IMA_OPR_STS] = IACS_RDY;
	regs[FG_IMA_EXP_STS] = 0;
	regs[FG_IMA_HW_STS] = 0;
	regs[FG_MEM_INTF_CFG] = 0;
	regs[FG_IMA_CTL] = 0;
}

/* fg-memif's single mode: a word at a time, WR_DATA3 written last. */
static void test_sram_write(void)
{
	static const uint8_t b[6] = { 1, 2, 3, 4, 5, 6 };
	memset(sram, 0, sizeof sram);
	ima_idle();
	sram_words = true;
	sram[10] = 0xaabbccdd;
	sram_writes = 0;
	CHECK(sram_write(10, 1, b, 1));
	CHECK(sram[10] == 0xaabb01dd && sram_writes == 1);
	CHECK(regs[FG_IMA_BYTE_EN] == BIT(1) && regs[FG_IMA_WR_DATA3] == 0);
	CHECK(regs[FG_IMA_CTL] == IMA_WR_EN);
	CHECK(!(regs[FG_MEM_INTF_CFG] & (MEM_ACCESS_REQ | IACS_SLCT)));
	CHECK(sram_write(11, 2, b, 6));
	CHECK(sram[11] == 0x02010000 && sram[12] == 0x06050403 && sram_writes == 3);
	CHECK(regs[FG_IMA_ADDR] == 12 && regs[FG_IMA_BYTE_EN] == 0x0f);
	/* An IMA error is cleared and the write done again. */
	regs[FG_IMA_EXP_STS] = 0x08;
	unsigned clears = ima_clears;
	sram[10] = 0;
	CHECK(sram_write(10, 0, b, 4) && sram[10] == 0x04030201 && ima_clears == clears + 1);
	CHECK(!(regs[FG_MEM_INTF_CFG] & (MEM_ACCESS_REQ | IACS_SLCT)));
	/* Held by someone else: nothing written. */
	regs[FG_MEM_INTF_CFG] = MEM_ACCESS_REQ;
	unsigned e = sram_errors;
	sram_writes = 0;
	CHECK(!sram_write(10, 0, b, 4) && !sram_writes && sram_errors == e + 1);
	regs[FG_MEM_INTF_CFG] = 0;
	sram_words = false;
}

/* fg_set_recharge_voltage on each zone change: the charger's recharge
 * comes from the gauge, also out of an inhibited charge. */
static void test_recharge_voltage(void)
{
	memset(sram, 0, sizeof sram);
	ima_idle();
	sram_words = true;
	sram_writes = 0;
	sram[SRAM_FLOAT_V] = 0x00ff0000;
	set_temp(250);
	set_mv(4160);
	vbus_on = true;
	regs[CHGR_STATUS_1] = 0x46;
	pm660_init();
	CHECK(sram_writes == 1);
	CHECK(sram_byte(SRAM_FLOAT_V, 1) == 149 && sram_byte(SRAM_FLOAT_V, 2) == 0xff);
	CHECK(recharge_set_mv == 4335);
	sram_writes = 0;
	step(CABLE_POLL_MS);
	CHECK(!sram_writes);
	/* Held already, as after a reboot: not written again. */
	pm660_init();
	CHECK(!sram_writes && recharge_set_mv == 4335);
	set_temp(470);
	step(CABLE_POLL_MS);
	CHECK(sram_byte(SRAM_FLOAT_V, 1) == 130 && sram_writes == 1);
	/* Not written: tried again at the next poll. */
	set_temp(150);
	regs[FG_MEM_INTF_CFG] = MEM_ACCESS_REQ;
	step(CABLE_POLL_MS);
	CHECK(sram_byte(SRAM_FLOAT_V, 1) == 130 && recharge_set_mv == 4035);
	regs[FG_MEM_INTF_CFG] = 0;
	step(CABLE_POLL_MS);
	CHECK(sram_byte(SRAM_FLOAT_V, 1) == 143 && recharge_set_mv == 4235);
	regs[CHGR_STATUS_1] = 2;
	sram_words = false;
}

static uint8_t test_profile[PM660_PROFILE_LEN];
static struct pm660_cell cell_profile;

static void init_with_profile(void)
{
	ima_idle();
	set_soc(0);
	regs[FG_SOC_INT_RT] = SOC_READY;
	soc_ready_in = 3;
	sram_writes = restarts = 0;
	ready = false;
	pm660_init();
}

/* qpnp-fg-gen3's profile_load_work and fg_hw_init's thresholds. */
static void test_profile_load(void)
{
	/* Zeros at the end as in the vendor's: words 75 and 79 are in it. */
	for (unsigned i = 0; i < 152; i++)
		test_profile[i] = (uint8_t)(i * 7 + 1);
	cell_profile = cell_46;
	cell_profile.profile = test_profile;
	cell_profile.cutoff_mv = 3420;
	cell_profile.empty_mv = 3380;
	cell_profile.float_mv = 4435;
	cell_profile.cc_cv_mv = 4425;
	cell_profile.sys_term_ma = -40;
	cell_profile.cutoff_ma = 50;
	cell_profile.chg_term_ma = 26;
	cell_profile.sync_sleep_ma = 30;
	test_board.gauge.pm660_cell = &cell_profile;
	memset(sram, 0, sizeof sram);
	sram[75] = 0x12345678;
	sram[SRAM_INTEGRITY] = 0x55000000;
	set_temp(250);
	set_mv(4000);
	vbus_on = true;
	sram_words = true;

	/* No integrity bit: the profile, thresholds and a restart. */
	init_with_profile();
	CHECK(!memcmp(&sram[SRAM_PROFILE], test_profile, PM660_PROFILE_LEN - 1));
	CHECK(sram_byte(SRAM_INTEGRITY, 3) == (HLOS_RESTART | PROFILE_LOAD_BIT));
	CHECK((sram[SRAM_INTEGRITY] & 0xffffff) == 0);
	CHECK(sram[75] == 0 && restarts == 1);
	CHECK(!(regs[FG_SOC_RESTART] & RESTART_GO));
	CHECK(!strcmp(profile_state, "loaded") && pm660_percent() == pm660_calc_fg_percent(200));
	CHECK(sram[SRAM_CUTOFF] == 0x36b8);
	CHECK(sram[SRAM_CUTOFF_I] == 0x000199 && sram[SRAM_SYS_TERM] == 0xfffeb9);
	CHECK(sram[SRAM_EMPTY_V] == 0x5800064c && sram[SRAM_SYNC_SLP] == 0x00070000);
	CHECK(sram[SRAM_FLOAT_V] == 0x009b9500 && sram[SRAM_VBATT_FUL] == 0x46cc);
	CHECK(sram[SRAM_ESR_DISCH] == 0x00400060 && sram[SRAM_ESR_CHG] == 0x60);
	CHECK(sram[SRAM_ESR_PULSE] == 0x0a000000);

	/* Longer ESR timers asleep, the awake ones back on waking. */
	pm660_asleep(true);
	CHECK(sram[SRAM_ESR_DISCH] == 0x02000200);
	pm660_asleep(false);
	CHECK(sram[SRAM_ESR_DISCH] == 0x00400060);

	/* The same profile held: nothing written, no restart. */
	init_with_profile();
	CHECK(!sram_writes && !restarts && !strcmp(profile_state, "already loaded"));
	/* As the bootloader's load marks it too. */
	sram[SRAM_INTEGRITY] = (uint32_t)(BOOTLOADER_LOAD | BOOTLOADER_RESTART | PROFILE_LOAD_BIT)
			       << 24;
	init_with_profile();
	CHECK(!sram_writes && !restarts);
	/* The gauge's own Rconn kept in the profile it compares. */
	sram[SRAM_INTEGRITY] |= RCONN_CONFIG;
	sram[SRAM_RSLOW_CHG] ^= 0x3c;
	init_with_profile();
	CHECK(!sram_writes && !restarts);
	sram[SRAM_INTEGRITY] &= ~(uint32_t)RCONN_CONFIG;
	init_with_profile();
	CHECK(restarts == 1 && !memcmp(&sram[SRAM_PROFILE], test_profile, PM660_PROFILE_LEN - 1));

	/* Another profile, or garbage beside the integrity bit, or a changed
	 * threshold: each loaded again. */
	sram[SRAM_PROFILE + 3] ^= 1;
	init_with_profile();
	CHECK(restarts == 1 && !memcmp(&sram[SRAM_PROFILE], test_profile, PM660_PROFILE_LEN - 1));
	sram[SRAM_INTEGRITY] = 0x31000000;
	init_with_profile();
	CHECK(restarts == 1 && sram_byte(SRAM_INTEGRITY, 3) == 0x09);
	sram[SRAM_CUTOFF] = 0;
	init_with_profile();
	CHECK(sram_writes == 1 && !restarts && sram[SRAM_CUTOFF] == 0x36b8);

	/* Unreadable SRAM: left alone. */
	regs[FG_IMA_OPR_STS] = 0;
	sram_writes = restarts = 0;
	ready = false;
	pm660_init();
	CHECK(!sram_writes && !restarts && !strcmp(profile_state, "unread"));
	ima_idle();
	sram_words = false;
	test_board.gauge.pm660_cell = &cell_46;
}

/* A latched MSOC_EMPTY on a full cell restarts the gauge, at most every
 * RECOVER_MS. */
static void test_false_empty(void)
{
	ima_idle();
	pm660_asleep(false);
	test_board.gauge.pm660_cell = &cell_46;
	set_temp(250);
	set_mv(4200);
	set_soc(200);
	vbus_on = false;
	ready = false;
	pm660_init();
	restarts = 0;
	set_soc(0);
	regs[FG_SOC_INT_RT] = SOC_READY | MSOC_EMPTY;
	soc_ready_in = 3;
	pm660_avg_ua();
	CHECK(avg_have);
	step(POLL_MS);
	CHECK(restarts == 1 && pm660_percent() == pm660_calc_fg_percent(200) && !empty_doubted);
	CHECK(!strcmp(gauge_since, "restart") && !avg_have);
	/* Back at 0% at once: not again until RECOVER_MS has passed. */
	set_soc(0);
	regs[FG_SOC_INT_RT] |= MSOC_EMPTY;
	step(POLL_MS);
	CHECK(restarts == 1 && empty_doubted && power_off_arm_calls == 2);
	for (unsigned t = 2 * POLL_MS; t < RECOVER_MS; t += POLL_MS)
		step(POLL_MS);
	CHECK(restarts == 1);
	soc_ready_in = 3;
	step(POLL_MS);
	CHECK(restarts == 2);
	/* Not near a full cell, or without MSOC_EMPTY: no restart. */
	set_soc(0);
	now += RECOVER_MS;
	set_mv(3650);
	step(POLL_MS);
	set_mv(4200);
	regs[FG_SOC_INT_RT] = SOC_READY;
	step(POLL_MS);
	CHECK(restarts == 2);
	set_soc(200);
	step(POLL_MS);
}

static void test_no_cell(void)
{
	ready = false;
	test_board.gauge.pm660_cell = NULL;
	pm660_init();
	CHECK(!ready && pm660_next_ms() == UINT32_MAX && pm660_percent() != 0);
	test_board.gauge.pm660_cell = &cell_41;
	pm660_init();
	CHECK(ready && regs[FG_THERM_C1] == 0x9d);
	CHECK(regs[CHGR_FCC] == 16 && regs[CHGR_FV] == 126);
}

/* What reaches the charger with the Gen 6's own cell. */
static void test_hoki_charge(void)
{
	memset(regs, 0, sizeof regs);
	memset(sram, 0, sizeof sram);
	ima_idle();
	sram_words = true;
	regs[CHGR_CFG2] = 0xc0;
	regs[USBIN_APSD] = 0x01;
	set_soc(124);
	set_mv(4000);
	set_temp(250);
	vbus_on = true;
	ready = false;
	soc_ready_in = 3;
	test_board.gauge.pm660_cell = board_hoki.gauge.pm660_cell;
	pm660_init();
	CHECK(ready && charge_enabled() && !regs[CHGR_CFG2]);
	CHECK(regs[USBIN_ICL] == 14 && regs[CHGR_FCC] == 12);
	CHECK(regs[CHGR_FV] == 128 && pm660_calc_fv_mv(128) == 4447);
	CHECK(sram_byte(SRAM_FLOAT_V, 1) == pm660_calc_fg_thr_code(4350));
	regs[USBIN_APSD] = 0x10;
	set_temp(100);
	step(CABLE_POLL_MS);
	CHECK(regs[USBIN_ICL] == 20 && regs[CHGR_FCC] == 6 && regs[CHGR_FV] == 128);
	regs[USBIN_APSD] = 0x08;
	set_temp(500);
	step(CABLE_POLL_MS);
	CHECK(regs[USBIN_ICL] == 32 && regs[CHGR_FCC] == 12 && regs[CHGR_FV] == 95);
	CHECK(pm660_calc_fv_mv(95) == 4200 && charge_enabled());
	set_temp(585);
	step(CABLE_POLL_MS);
	CHECK(!charge_enabled());
	set_temp(250);
	step(CABLE_POLL_MS);
	CHECK(charge_enabled() && regs[CHGR_FV] == 128);
	set_temp(10);
	step(CABLE_POLL_MS);
	CHECK(!charge_enabled());
	sram_words = false;
	regs[USBIN_APSD] = 0;
	set_temp(250);
	test_board.gauge.pm660_cell = &cell_46;
}

int main(void)
{
	test_decoding();
	test_codes();
	test_zones();
	test_beluga_limits();
	test_hoki_limits();
	test_driver();
	test_temp_text();
	test_coulomb_counter();
	test_nominal_capacity();
	test_sram_write();
	test_recharge_voltage();
	test_profile_load();
	test_false_empty();
	test_off_at_start();
	test_no_cell();
	test_hoki_charge();
	if (failures)
		printf("%d failures\n", failures);
	return failures != 0;
}
