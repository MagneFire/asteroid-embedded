/* The MAX17050 register decoding. */
#include <stdio.h>
#include "soc/max17050.h"
#include "soc/charge_policy.h"
#include "check.h"

int main(void)
{
	CHECK(max17050_calc_uah(1, 10000) == 500);
	CHECK(max17050_calc_uah(0x01d3, 10000) == 233500);
	CHECK(max17050_calc_uah(0xffff, 10000) == -500);
	CHECK(max17050_calc_uah(1, 20000) == 250);
	CHECK(max17050_calc_percent(0x0000) == 0);
	CHECK(max17050_calc_percent(0x32ff) == 50);
	CHECK(max17050_calc_percent(0x6400) == 100);
	/* A gauge that overshoots stays at 100. */
	CHECK(max17050_calc_percent(0x6600) == 100);
	/* narwhal's vendor: 1 % shows as empty and 95 % as full. */
	CHECK(max17050_calc_scaled_percent(0x0100, 95, 1) == 0);
	CHECK(max17050_calc_scaled_percent(0x0000, 95, 1) == 0);
	CHECK(max17050_calc_scaled_percent(0x5f00, 95, 1) == 100);
	CHECK(max17050_calc_scaled_percent(0x6400, 95, 1) == 100);
	CHECK(max17050_calc_scaled_percent(0x3000, 95, 1) == 50);
	CHECK(max17050_calc_scaled_percent(0x32ff, 0, 0) == 50);

	CHECK(max17050_calc_mv(0) == 0);
	CHECK(max17050_calc_mv(51200) == 4000);
	CHECK(max17050_calc_mv(0xffff) == 5119);

	/* 10 mOhm: 156.25 uA a count, the gauge counts charging as positive. */
	CHECK(max17050_calc_ua(0, 10000) == 0);
	CHECK(max17050_calc_ua(1000, 10000) == -156250);
	CHECK(max17050_calc_ua((uint16_t)-1000, 10000) == 156250);
	CHECK(max17050_calc_ua(0x7fff, 10000) == -5119843);
	CHECK(max17050_calc_ua(0x8000, 10000) == 5120000);

	/* Whole gauge degrees land on the vendor's table. */
	CHECK(max17050_calc_decidegrees(25 * 256) == 256);
	CHECK(max17050_calc_decidegrees(0) == 22);
	CHECK(max17050_calc_decidegrees((uint16_t)(-10 * 256)) == -101);
	/* In between it interpolates. */
	CHECK(max17050_calc_decidegrees(25 * 256 + 128) == 261);
	/* Past either end it holds the end. */
	CHECK(max17050_calc_decidegrees((uint16_t)(-40 * 256)) == -302);
	CHECK(max17050_calc_decidegrees(100 * 256) == 800);

	/* A fresh model: 39 % of 776 is 302; the accumulator is a sixteenth. */
	CHECK(max17050_calc_remcap(0x2706, 776) == 302);
	CHECK(max17050_calc_remcap(0x6400, 776) == 776);
	CHECK(max17050_calc_dqacc(776) == 48);

	/* The MAX17055 by its name, its level rounded from 1 % up, a half
	 * down as its vendor does. */
	CHECK(max17055_is_devname(0x4000) && max17055_is_devname(0x4010));
	CHECK(!max17055_is_devname(MAX17050_DEVNAME_ID));
	CHECK(max17055_calc_percent(0x0000) == 0);
	CHECK(max17055_calc_percent(0x00ff) == 0);
	CHECK(max17055_calc_percent(0x0181) == 2);
	CHECK(max17055_calc_percent(0x0180) == 1);
	CHECK(max17055_calc_percent(0x6380) == 99 && max17055_calc_percent(0x6381) == 100);
	CHECK(max17055_calc_percent(0x64ff) == 100);

	/* Its cold QRTables: normal above -5 C, the -10 C pair to -15 C,
	 * the -20 C pair below, each only where the model has it. */
	struct max17055_model m = { .qrtbl = { 0x1b80, 0x0d80, 0x0680, 0x0580 },
				    .qrtbl_n10 = { 0x1880, 0x0000 },
				    .qrtbl_n20 = { 0x2d80, 0x0000 } };
	CHECK(max17055_cold_qrtbl(&m, 250) == NULL);
	CHECK(max17055_cold_qrtbl(&m, -49) == NULL);
	CHECK(max17055_cold_qrtbl(&m, -50) == m.qrtbl_n10);
	CHECK(max17055_cold_qrtbl(&m, -149) == m.qrtbl_n10);
	CHECK(max17055_cold_qrtbl(&m, -150) == m.qrtbl_n20);
	m.qrtbl_n20[0] = 0;
	CHECK(max17055_cold_qrtbl(&m, -200) == NULL);
	/* The same units: 10 mOhm, 5 uVh and 78.125 uV a count. */
	CHECK(max17050_calc_uah(0x034e, 10000) == 423000);
	CHECK(max17050_calc_mv(0xd780) == 4310);

	CHECK(max17050_has_lost_model(0x0002));
	CHECK(!max17050_has_lost_model(0x0008));
	CHECK(max17050_is_battery_missing(0x0008));
	CHECK(!max17050_is_battery_missing(0x0002));

	/* Too hot stops, and needs a degree to start again. */
	struct charge_policy p = { 0 };
	struct charge_input input = { .now = 100000,
				      .valid = true,
				      .current_valid = true,
				      .temp = 300,
				      .percent = 50,
				      .voltage_mv = 3800,
				      .charge_ma = 100 };
	CHECK(!charge_policy_step(&p, &input));
	input.temp = 530;
	CHECK(charge_policy_step(&p, &input));
	input.temp = 525;
	CHECK(charge_policy_step(&p, &input));
	input.temp = 519;
	CHECK(!charge_policy_step(&p, &input));

	/* Warm: 10 minutes on, 5 off, down to 42 C, across the timer's wrap. */
	p = (struct charge_policy){ 0 };
	input.temp = 450;
	input.now = 0xfffff000u;
	CHECK(!charge_policy_step(&p, &input));
	input.now += 599000;
	CHECK(!charge_policy_step(&p, &input));
	input.now += 1000;
	CHECK(charge_policy_step(&p, &input));
	input.now += 299000;
	CHECK(charge_policy_step(&p, &input));
	input.now += 1000;
	CHECK(!charge_policy_step(&p, &input));
	input.now += 600000;
	input.temp = 421;
	CHECK(charge_policy_step(&p, &input));
	input.temp = 419;
	CHECK(!charge_policy_step(&p, &input));

	/* Nothing known, no charging. */
	input.valid = false;
	CHECK(charge_policy_step(&p, &input));
	CHECK(!charge_is_temp_plausible(-200) && !charge_is_temp_plausible(800) &&
	      charge_is_temp_plausible(250));

	/* The rate: reduced over 4.1 V, back at 3.9 V. */
	p = (struct charge_policy){ 0 };
	input = (struct charge_input){ .now = 100000,
				       .valid = true,
				       .current_valid = true,
				       .temp = 300,
				       .percent = 50,
				       .voltage_mv = 4100,
				       .charge_ma = 100 };
	charge_policy_step(&p, &input);
	CHECK(!p.reduced);
	input.voltage_mv = 4101;
	charge_policy_step(&p, &input);
	CHECK(p.reduced);
	input.voltage_mv = 3901;
	charge_policy_step(&p, &input);
	CHECK(p.reduced);
	input.voltage_mv = 3900;
	charge_policy_step(&p, &input);
	CHECK(!p.reduced);

	/* Full by low charge current, only that direction, and again from 98 %. */
	p = (struct charge_policy){ 0 };
	input = (struct charge_input){ .now = 100000,
				       .valid = true,
				       .current_valid = true,
				       .temp = 300,
				       .percent = 99,
				       .voltage_mv = 4300,
				       .charge_ma = 10 };
	CHECK(!charge_policy_step(&p, &input));
	input.percent = 100;
	input.charge_ma = -10;
	for (int i = 0; i < 6; i++)
		CHECK(!charge_policy_step(&p, &input));
	input.charge_ma = 10;
	input.current_valid = false;
	CHECK(!charge_policy_step(&p, &input));
	input.current_valid = true;
	for (int i = 0; i < 4; i++)
		CHECK(!charge_policy_step(&p, &input));
	CHECK(charge_policy_step(&p, &input));
	input.percent = 99;
	CHECK(charge_policy_step(&p, &input));
	input.percent = 98;
	CHECK(!charge_policy_step(&p, &input));

	/* Already full at the first reading, long after the timer started. */
	p = (struct charge_policy){ 0 };
	input = (struct charge_input){ .now = 4000000,
				       .valid = true,
				       .current_valid = true,
				       .temp = 300,
				       .percent = 100,
				       .voltage_mv = 4300,
				       .charge_ma = 200 };
	CHECK(!charge_policy_step(&p, &input));

	/* Full by time, counted from reaching 100 %. */
	p = (struct charge_policy){ 0 };
	input = (struct charge_input){ .now = 100000,
				       .valid = true,
				       .current_valid = true,
				       .temp = 300,
				       .percent = 90,
				       .voltage_mv = 4300,
				       .charge_ma = 200 };
	CHECK(!charge_policy_step(&p, &input));
	input.now += 3000000;
	input.percent = 99;
	CHECK(!charge_policy_step(&p, &input));
	input.percent = 100;
	CHECK(!charge_policy_step(&p, &input));
	input.now += 1800000;
	CHECK(charge_policy_step(&p, &input));

	/* Catfish's cell asleep: at least 12 mA, at least 10 minutes, each
	 * minute close to empty. */
	CHECK(charge_calc_empty_wait_ms(50, -5000, 415) == 61005000);
	CHECK(charge_calc_empty_wait_ms(50, -30000, 415) == 24402000);
	CHECK(charge_calc_empty_wait_ms(50, 30000, 415) == 24402000);
	CHECK(charge_calc_empty_wait_ms(4, 0, 415) == 3735000);
	CHECK(charge_calc_empty_wait_ms(3, -200000, 415) == 600000);
	CHECK(charge_calc_empty_wait_ms(2, 0, 415) == 60000);
	CHECK(charge_calc_empty_wait_ms(0, -100000, 415) == 60000);
	CHECK(charge_calc_percent_from_mv(3300) == 0);
	CHECK(charge_calc_percent_from_mv(3650) == 8);
	CHECK(charge_calc_percent_from_mv(4400) == 100);

	puts(failures ? "gauge_test: FAILED" : "gauge_test: ok");
	return failures != 0;
}
