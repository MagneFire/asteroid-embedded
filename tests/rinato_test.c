#include <stdio.h>
#include <string.h>
#include "check.h"
#include "batt_therm.h"
#include "board_rev.h"
#include "soc/exynos3250/cpu_opp.c"
#include "display/s6e63j0x03.h"
#include "dsim_pkt.h"
#include "idle_block.h"
#include "mshc_clk.h"
#include "s2mps14_rtc.h"
#include "spi_div.h"
#include "uart_div.h"

#define MODEL24 S2MPS14_RTC_CTRL_MODEL24
#define BCD     S2MPS14_RTC_CTRL_BCD

static bool decode(uint8_t s, uint8_t m, uint8_t h, uint8_t d, uint8_t mo, uint8_t y, uint8_t ctrl,
		   uint32_t *secs, uint32_t *year)
{
	const uint8_t r[S2MPS14_RTC_N] = { s, m, h, 0, d, mo, y };
	return s2mps14_rtc_decode(r, ctrl, secs, year);
}

static void rtc(void)
{
	uint8_t r[S2MPS14_RTC_N];
	uint32_t secs = 0, year = 0;
	s2mps14_rtc_encode(1797695850, r);
	const uint8_t want[S2MPS14_RTC_N] = { 30, 57, 15 | 0x40, 0x40, 19, 12, 26 };
	CHECK(!memcmp(r, want, sizeof r));
	CHECK(s2mps14_rtc_decode(r, MODEL24, &secs, &year) && secs == 1797695850 && year == 2026);

	CHECK(!decode(0x10, 0x11, 0x12, 0x10, 0x12, 0x26, BCD | MODEL24, &secs, &year));
	CHECK(decode(0, 5, 12, 29, 2, 24, MODEL24, &secs, &year) && secs == 1709208300);

	CHECK(decode(0, 0, 0, 1, 1, 13, MODEL24, &secs, &year) && secs == 1356998400 &&
	      year == S2MPS14_RTC_UNSET_YEAR);
	CHECK(!decode(0, 0, 0, 1, 13, 26, MODEL24, &secs, &year));
	CHECK(!decode(0, 0, 0, 29, 2, 25, MODEL24, &secs, &year));
	CHECK(!decode(0, 0, 0, 0, 1, 26, MODEL24, &secs, &year));
	CHECK(!decode(60, 0, 0, 1, 1, 26, MODEL24, &secs, &year));
	CHECK(!decode(0, 0, 24, 1, 1, 26, MODEL24, &secs, &year));
	CHECK(!decode(0x5a, 0, 0, 1, 1, 0x26, BCD | MODEL24, &secs, &year));

	s2mps14_rtc_encode(1709165100 - 600, r);
	CHECK(r[2] == 23 + 0x40 && r[4] == 28 && r[5] == 2 && r[6] == 24);
}

static void straps(void)
{
	CHECK(board_rev((const unsigned[]){ 0, 1, 1, 0 }) == 6);
	CHECK(board_rev((const unsigned[]){ 1, 0, 0, 0 }) == 1);
	CHECK(board_rev((const unsigned[]){ 0, 0, 0, 1 }) == BOARD_REV_NEO);
	CHECK(board_rev((const unsigned[]){ 1, 1, 1, 1 }) == 15);
	CHECK(board_rev((const unsigned[]){ 0, 2, 0, 0 }) == 2);
}

static void packets(void)
{
	uint32_t h, w[DSIM_PAYLOAD_WORDS];
	CHECK(dsim_dcs_packet((const uint8_t[]){ 0x11 }, 1, &h, w) == 0 && h == 0x00001105);
	CHECK(dsim_dcs_packet((const uint8_t[]){ 0x35, 0x00 }, 2, &h, w) == 0 && h == 0x00003515);
	CHECK(dsim_dcs_packet((const uint8_t[]){ 0x51, 0x26 }, 2, &h, w) == 0 && h == 0x00265115);
	CHECK(dsim_dcs_packet((const uint8_t[]){ 0x30, 0x00, 0x00 }, 3, &h, w) == 1 &&
	      h == 0x00000339 && w[0] == 0x00000030);
	CHECK(dsim_dcs_packet((const uint8_t[]){ 0x2a, 0x00, 0x14, 0x01, 0x53 }, 5, &h, w) == 2 &&
	      h == 0x00000539 && w[0] == 0x0114002a && w[1] == 0x53);
	CHECK(dsim_dcs_packet(s6e63j0x03_get_gamma(255), S6E63J0X03_GAMMA_LEN, &h, w) == 7 &&
	      h == 0x00001c39 && (w[0] & 0xff) == 0xd4 && w[6] == 0x57013f01u);
	uint8_t big[DSIM_PAYLOAD_MAX + 1] = { 0 };
	CHECK(dsim_dcs_packet(big, sizeof big, &h, w) < 0);
	CHECK(dsim_dcs_packet(big, 0, &h, w) < 0);
	CHECK(dsim_header(DSI_MAX_RETURN, 6, 0) == 0x00000637);
	CHECK(dsim_header(DSI_DCS_READ, 0x0a, 0) == 0x00000a06);
}

static void replies(void)
{
	uint8_t b[8] = { 0 };
	CHECK(dsim_rx_parse((const uint32_t[]){ 0x00009c21 }, 1, b, 1) == 1 && b[0] == 0x9c);
	CHECK(dsim_rx_parse((const uint32_t[]){ 0x00341222 }, 1, b, 2) == 2 && b[0] == 0x12 &&
	      b[1] == 0x34);
	CHECK(dsim_rx_parse((const uint32_t[]){ 0x0000061c, 0x44332211, 0x00006655 }, 3, b, 6) ==
		      6 &&
	      !memcmp(b, "\x11\x22\x33\x44\x55\x66", 6));
	CHECK(dsim_rx_parse((const uint32_t[]){ 0x0000061c, 0x44332211, 0x00006655 }, 3, b, 4) ==
	      4);
	CHECK(dsim_rx_parse((const uint32_t[]){ 0x0000061c, 0x44332211 }, 2, b, 6) < 0);
	CHECK(dsim_rx_parse((const uint32_t[]){ 0x00100002 }, 1, b, 1) < 0);
	CHECK(dsim_rx_parse(NULL, 0, b, 1) < 0);
}

static void emmc_clocks(void)
{
	uint32_t got;
	CHECK(mshc_calc_pre_ratio(400000000, 100000000, &got) == 3 && got == 100000000);
	CHECK(mshc_calc_pre_ratio(450000000, 100000000, &got) == 4 && got == 90000000);
	CHECK(mshc_calc_pre_ratio(12000000, 100000000, &got) == 0 && got == 12000000);
	CHECK(mshc_calc_pre_ratio(400000000, 1000000, &got) == 255 && got == 1562500);
	CHECK(mshc_calc_clkdiv(50000000, 400000, &got) == 63 && got == 396825);
	CHECK(mshc_calc_clkdiv(50000000, 50000000, &got) == 0 && got == 50000000);
	CHECK(mshc_calc_clkdiv(50000000, 52000000, &got) == 0 && got == 50000000);
	CHECK(mshc_calc_clkdiv(50000000, 26000000, &got) == 1 && got == 25000000);
	CHECK(mshc_calc_clkdiv(45000000, 400000, &got) == 57 && got == 394736);
	CHECK(mshc_calc_clkdiv(200000000, 100000, &got) == 255 && got == 392156);
}

static void uart_clocks(void)
{
	uint32_t got, div, frac;
	CHECK(uart_calc_sclk_ratio(400000000, 100000000, &got) == 3 && got == 100000000);
	CHECK(uart_calc_sclk_ratio(24000000, 100000000, &got) == 0 && got == 24000000);
	CHECK(uart_calc_sclk_ratio(1600000000, 100000000, &got) == 15 && got == 100000000);
	CHECK(uart_calc_sclk_ratio(2000000000, 100000000, &got) == 15 && got == 125000000);
	CHECK(uart_calc_baud_div(100000000, 3000000, &div, &frac, &got) && div == 1 && frac == 1 &&
	      got == 3030303);
	CHECK(uart_calc_baud_div(100000000, 115200, &div, &frac, &got) && div == 53 && frac == 4 &&
	      got == 115207);
	CHECK(uart_calc_baud_div(100000000, 921600, &div, &frac, &got) && div == 5 && frac == 13 &&
	      got == 917431);
	CHECK(uart_calc_baud_div(100000000, 3125000, &div, &frac, &got) && div == 1 && frac == 0);
	CHECK(!uart_calc_baud_div(100000000, 4000000, &div, &frac, &got));
	CHECK(!uart_calc_baud_div(24000000, 3000000, &div, &frac, &got));
	CHECK(uart_calc_baud_div(24000000, 115200, &div, &frac, &got) && div == 12 && frac == 0 &&
	      got == 115384);
	CHECK(!uart_calc_baud_div(100000000, 0, &div, &frac, &got));
	CHECK(!uart_calc_baud_div(100000000, 1, &div, &frac, &got));
}

static void spi_clocks(void)
{
	uint32_t ratio, pre, got;
	CHECK(spi_calc_clk_div(400000000, 5000000, &ratio, &pre, &got) && ratio == 3 && pre == 9 &&
	      got == 5000000);
	CHECK(spi_calc_clk_div(400000000, 50000000, &ratio, &pre, &got) && pre == 0 &&
	      got == 50000000);
	CHECK(spi_calc_clk_div(400000000, 7000000, &ratio, &pre, &got) && pre == 7 &&
	      got == 6250000);
	CHECK(spi_calc_clk_div(24000000, 5000000, &ratio, &pre, &got) && ratio == 0 && pre == 2 &&
	      got == 4000000);
	CHECK(spi_calc_clk_div(4000000000u, 5000000, &ratio, &pre, &got) == false);
	CHECK(!spi_calc_clk_div(400000000, 100000, &ratio, &pre, &got));
	CHECK(!spi_calc_clk_div(400000000, 0, &ratio, &pre, &got));
	CHECK(!spi_calc_clk_div(0, 5000000, &ratio, &pre, &got));
}

static void brightness(void)
{
	CHECK(s6e63j0x03_get_gamma(51) == s6e63j0x03_get_gamma(0));
	CHECK(s6e63j0x03_get_gamma(54) != s6e63j0x03_get_gamma(51));
	CHECK(s6e63j0x03_get_gamma(204) != s6e63j0x03_get_gamma(207));
	const uint8_t *gamma = s6e63j0x03_get_gamma(255);
	CHECK(gamma[0] == 0xd4 && gamma[4] == 0x38 && gamma[S6E63J0X03_GAMMA_LEN - 1] == 0x57);
	CHECK(s6e63j0x03_get_gamma(0)[4] == 0x7f && s6e63j0x03_get_gamma(100)[4] == 0x65);
	CHECK(s6e63j0x03_get_white(0, 2) == 0x26);
	CHECK(s6e63j0x03_get_white(0, 1) == 0xff);
	CHECK(s6e63j0x03_get_white(255, 2) == 0xff);
}

/* Rows from a model of the vendor's calculator, fed the same calibration. */
static const uint8_t own_mtp[S6E63J0X03_MTP_LEN] = {
	0x00, 0x00, 0x00, 0x38, 0x61, 0x64, 0x5e, 0x5d, 0x60, 0x25, 0x24, 0x24, 0x1f, 0x1c,
	0x1f, 0x2a, 0x2a, 0x29, 0x2e, 0x2d, 0x2e, 0x01, 0x39, 0x01, 0x54, 0x01, 0x70,
};
/* clang-format off */
static const uint8_t own_rows[5][S6E63J0X03_GAMMA_LEN] = {
	{ 0xd4, 0x00, 0x00, 0x00, 0x7f, 0x7f, 0x7f, 0x52, 0x6b, 0x6f, 0x26, 0x29, 0x2d, 0x21,
	  0x20, 0x23, 0x31, 0x31, 0x31, 0x34, 0x34, 0x34, 0x00, 0xa1, 0x00, 0xa6, 0x00, 0xbb },
	{ 0xd4, 0x00, 0x00, 0x00, 0x65, 0x7b, 0x7d, 0x5d, 0x66, 0x68, 0x24, 0x23, 0x26, 0x25,
	  0x24, 0x24, 0x2d, 0x2b, 0x2d, 0x31, 0x30, 0x31, 0x00, 0xdb, 0x00, 0xeb, 0x00, 0xff },
	{ 0xd4, 0x00, 0x00, 0x00, 0x3d, 0x66, 0x68, 0x65, 0x66, 0x67, 0x24, 0x23, 0x24, 0x23,
	  0x21, 0x23, 0x2c, 0x2a, 0x2c, 0x30, 0x30, 0x2f, 0x00, 0xfe, 0x01, 0x11, 0x01, 0x29 },
	{ 0xd4, 0x00, 0x00, 0x00, 0x2e, 0x4f, 0x52, 0x61, 0x60, 0x62, 0x25, 0x25, 0x25, 0x21,
	  0x1e, 0x20, 0x2a, 0x2a, 0x2a, 0x2f, 0x2f, 0x2e, 0x01, 0x1c, 0x01, 0x33, 0x01, 0x4e },
	{ 0xd4, 0x00, 0x00, 0x00, 0x37, 0x61, 0x64, 0x5e, 0x5d, 0x60, 0x25, 0x24, 0x24, 0x1f,
	  0x1c, 0x1f, 0x2a, 0x2a, 0x29, 0x2e, 0x2d, 0x2e, 0x01, 0x38, 0x01, 0x53, 0x01, 0x6f },
};
/* clang-format on */
/* A made-up panel with a dark level past the vendor's cap. */
static const uint8_t other_mtp[S6E63J0X03_MTP_LEN] = {
	0x02, 0x01, 0x05, 0x40, 0x50, 0x60, 0x30, 0x3d, 0x3a, 0x20, 0x22, 0x24, 0x1a, 0x1c,
	0x1e, 0x28, 0x29, 0x2a, 0x30, 0x31, 0x32, 0x01, 0x00, 0x01, 0x50, 0x01, 0x9f,
};
/* clang-format off */
static const uint8_t other_rows[5][S6E63J0X03_GAMMA_LEN] = {
	{ 0xd4, 0x02, 0x01, 0x05, 0x7f, 0x7f, 0x7f, 0x56, 0x63, 0x6d, 0x26, 0x27, 0x2d, 0x00,
	  0x04, 0x01, 0x2e, 0x2f, 0x31, 0x32, 0x33, 0x34, 0x00, 0x93, 0x00, 0xb4, 0x01, 0x25 },
	{ 0xd4, 0x02, 0x01, 0x05, 0x7f, 0x7f, 0x7f, 0x56, 0x59, 0x5e, 0x01, 0x0b, 0x09, 0x20,
	  0x22, 0x24, 0x29, 0x2b, 0x2c, 0x2f, 0x30, 0x31, 0x00, 0xc0, 0x00, 0xf5, 0x01, 0x58 },
	{ 0xd4, 0x02, 0x01, 0x05, 0x7f, 0x7f, 0x7f, 0x45, 0x4d, 0x4c, 0x10, 0x15, 0x15, 0x1e,
	  0x20, 0x22, 0x29, 0x2a, 0x2b, 0x2f, 0x2f, 0x30, 0x00, 0xda, 0x01, 0x1b, 0x01, 0x76 },
	{ 0xd4, 0x02, 0x01, 0x05, 0x7f, 0x6b, 0x7f, 0x38, 0x42, 0x3f, 0x1b, 0x1f, 0x20, 0x1c,
	  0x1e, 0x20, 0x28, 0x29, 0x2a, 0x2f, 0x30, 0x30, 0x00, 0xee, 0x01, 0x38, 0x01, 0x8c },
	{ 0xd4, 0x02, 0x01, 0x05, 0x7f, 0x7f, 0x7f, 0x30, 0x3d, 0x3a, 0x20, 0x22, 0x24, 0x1a,
	  0x1c, 0x1e, 0x28, 0x29, 0x2a, 0x30, 0x31, 0x32, 0x01, 0x00, 0x01, 0x50, 0x01, 0x9e },
};
/* clang-format on */

static void calibrated_rows(const uint8_t *mtp, const uint8_t rows[5][S6E63J0X03_GAMMA_LEN])
{
	static const uint8_t levels[5] = { 0, 100, 150, 200, 255 };
	CHECK(s6e63j0x03_calibrate(mtp));
	for (unsigned i = 0; i < 5; i++)
		CHECK(!memcmp(s6e63j0x03_get_gamma(levels[i]), rows[i], S6E63J0X03_GAMMA_LEN));
}

static void calibration(void)
{
	const uint8_t *fixed = s6e63j0x03_get_gamma(255), *fixed_dim = s6e63j0x03_get_gamma(0);
	calibrated_rows(other_mtp, other_rows);
	calibrated_rows(own_mtp, own_rows);
	CHECK(s6e63j0x03_get_gamma(255) != fixed);

	uint8_t bad[S6E63J0X03_MTP_LEN];
	memset(bad, 0xff, sizeof bad);
	CHECK(!s6e63j0x03_calibrate(bad) && s6e63j0x03_get_gamma(255) == fixed);
	CHECK(s6e63j0x03_calibrate(own_mtp));
	memset(bad, 0, sizeof bad);
	CHECK(!s6e63j0x03_calibrate(bad) && s6e63j0x03_get_gamma(255) == fixed);
	memcpy(bad, own_mtp, sizeof bad);
	bad[3] = 0x80;
	CHECK(!s6e63j0x03_calibrate(bad));
	memcpy(bad, own_mtp, sizeof bad);
	bad[21] = 0x02;
	CHECK(!s6e63j0x03_calibrate(bad));
	memcpy(bad, own_mtp, sizeof bad);
	bad[21] = 0x00;
	bad[22] = 0x7f;
	CHECK(!s6e63j0x03_calibrate(bad));
	memcpy(bad, own_mtp, sizeof bad);
	bad[0] = 0x08;
	CHECK(!s6e63j0x03_calibrate(bad) && s6e63j0x03_get_gamma(0) == fixed_dim);
}

static int key_fails, key_ons, key_offs, reads, read_short, flip_read;

static int fake_key(bool on)
{
	if (on)
		key_ons++;
	else
		key_offs++;
	return on && key_fails ? -1 : 0;
}

static int fake_read(uint8_t cmd, uint8_t *buf, unsigned n)
{
	CHECK(cmd == 0xd4 && n == S6E63J0X03_MTP_LEN);
	memcpy(buf, own_mtp, n);
	if (++reads == flip_read)
		buf[10] ^= 1;
	return reads == read_short ? (int)n - 1 : (int)n;
}

static enum s6e63j0x03_cal load(int fail_key, int short_read, int flip)
{
	uint8_t mtp[S6E63J0X03_MTP_LEN];
	key_fails = fail_key;
	read_short = short_read;
	flip_read = flip;
	key_ons = key_offs = reads = 0;
	return s6e63j0x03_load(fake_key, fake_read, mtp);
}

static void calibration_load(void)
{
	uint8_t bad[S6E63J0X03_MTP_LEN];
	memset(bad, 0, sizeof bad);
	CHECK(!s6e63j0x03_calibrate(bad));
	const uint8_t *fixed = s6e63j0x03_get_gamma(255);

	CHECK(load(1, 0, 0) == S6E63J0X03_CAL_NO_KEY && !reads && key_offs == 1);
	CHECK(load(0, 2, 0) == S6E63J0X03_CAL_NO_READ && reads == 2 && key_offs == 1);
	CHECK(load(0, 1, 0) == S6E63J0X03_CAL_NO_READ && reads == 1);
	CHECK(load(0, 0, 2) == S6E63J0X03_CAL_UNSTABLE && reads == 2);
	CHECK(s6e63j0x03_get_gamma(255) == fixed);

	CHECK(load(0, 0, 0) == S6E63J0X03_CAL_OK && key_ons == 1 && key_offs == 1);
	CHECK(!memcmp(s6e63j0x03_get_gamma(255), own_rows[4], S6E63J0X03_GAMMA_LEN));
	CHECK(load(1, 0, 0) == S6E63J0X03_CAL_NO_KEY);
	CHECK(!memcmp(s6e63j0x03_get_gamma(255), own_rows[4], S6E63J0X03_GAMMA_LEN));
}

static void cpu_points(void)
{
	for (unsigned i = 0; i < CPU_OPPS; i++) {
		const struct cpu_opp *o = &cpu_opps[i];
		uint8_t sel;
		CHECK(apll_calc_hz(o->pms, 24000000) == o->mhz * 1000000u);
		CHECK(!(o->pms & ~APLL_PMS_MASK) && !(o->div0 & ~DIV_CPU0_MASK));
		CHECK(!(o->div0 & DIV_CPU0_CORES));
		CHECK(cpu_opp_by_mhz(o->mhz) == o && cpu_opp_by_pms(o->pms | 0xa0000000u) == o);
		CHECK(o->voltage_uv <= CPU_UV_MAX && buck_calc_sel(o->voltage_uv, &sel) &&
		      buck_calc_uv(sel) == o->voltage_uv);
		CHECK(!i || (o[-1].mhz > o->mhz && o[-1].voltage_uv >= o->voltage_uv));
		CHECK(o->mhz / ((o->div0 >> 16 & 7) + 1) <= 225);
		for (unsigned j = 0; j < CPU_OPPS; j++) {
			const struct cpu_opp *to = &cpu_opps[j];
			uint32_t change_uv =
					 cpu_opp_calc_change_uv(o, to, &cpu_opps[0], CPU_UV_MAX),
				 div = cpu_opp_calc_change_div0(o, to);
			CHECK(change_uv >= o->voltage_uv && change_uv >= to->voltage_uv &&
			      change_uv <= CPU_UV_MAX);
			CHECK(cpu_opp_has_same_vco(o, to) || change_uv >= 1025000);
			for (unsigned sh = 0; sh < 32; sh += 4)
				CHECK((div >> sh & 0xf) >= (o->div0 >> sh & 0xf) &&
				      (div >> sh & 0xf) >= (to->div0 >> sh & 0xf));
		}
	}
	const struct cpu_opp *a = cpu_opp_by_mhz(800), *b = cpu_opp_by_mhz(200),
			     *c = cpu_opp_by_mhz(300);
	CHECK(a->voltage_uv == 1075000 && b->voltage_uv == 850000 && a->div0 == 0x01730010);
	CHECK(cpu_opp_has_same_vco(a, b) && cpu_opp_calc_change_uv(a, b, a, 1100000) == 1100000);
	CHECK(!cpu_opp_has_same_vco(b, c) && cpu_opp_calc_change_uv(b, c, a, 1100000) == 1025000);
	CHECK(cpu_opp_calc_uv(b, a, 1100000) == 950000 && cpu_opp_calc_uv(b, a, 925000) == 925000);
	CHECK(cpu_opp_calc_uv(a, a, 1000000) == 1000000 &&
	      cpu_opp_calc_uv(a, a, 1125000) == 1125000);
	CHECK(cpu_opp_calc_change_div0(b, c) == 0x01730010);
	CHECK(!cpu_opp_by_mhz(1100) && !cpu_opp_by_pms(201u << 16 | 3 << 8 | 1));
	CHECK(!apll_calc_hz(0, 24000000));
	uint8_t sel;
	CHECK(buck_calc_sel(850000, &sel) && sel == 0x48);
	CHECK(buck_calc_sel(1150000, &sel) && sel == 0x78);
	CHECK(buck_calc_sel(850001, &sel) && sel == 0x49);
	CHECK(!buck_calc_sel(1150001, &sel) && !buck_calc_sel(399999, &sel));
}

static void alarms(void)
{
	uint8_t encoded[S2MPS14_RTC_N], alarm[S2MPS14_RTC_N];
	s2mps14_rtc_encode(1797695850, encoded);
	s2mps14_rtc_alarm(1797695850, true, alarm);
	for (unsigned i = 0; i < S2MPS14_RTC_N; i++)
		CHECK(alarm[i] == (i == 3 ? 0 : (encoded[i] | 0x80)));
	s2mps14_rtc_alarm(1797695850, false, alarm);
	for (unsigned i = 0; i < S2MPS14_RTC_N; i++)
		CHECK(!(alarm[i] & 0x80));
}

static void idle_blocks(void)
{
	char names[128];
	const struct idle_state idle = { .pmic = true, .next_ms = 60000 };
	CHECK(!idle_calc_blocked(&idle, false) && !idle_calc_blocked(&idle, true));
	/* What stays on at all times does not count. */
	struct idle_state test_state = idle;
	test_state.gate_fsys = ~(1u << 13 | 1u << 5 | 3u);
	test_state.gate_peril = ~(3u << 16);
	CHECK(!idle_calc_blocked(&test_state, true));

	const struct {
		struct idle_state state;
		enum idle_block block;
	} one[] = {
		{ { .core1 = 3 }, BLOCK_CORE1 },
		{ { .lcd0 = 7 }, BLOCK_LCD0 },
		{ { .cam = 7 }, BLOCK_CAM },
		{ { .mfc = 7 }, BLOCK_MFC },
		{ { .g3d = 7 }, BLOCK_G3D },
		{ { .isp = 1 }, BLOCK_ISP },
		{ { .gate_fsys = 1u << 13 }, BLOCK_USB },
		{ { .gate_fsys = 1u << 5 }, BLOCK_EMMC },
		{ { .gate_fsys = 1u << 1 }, BLOCK_DMA },
		{ { .gate_peril = 1u << 16 }, BLOCK_SPI },
		{ { .uart_busy = true }, BLOCK_UART },
	};

	for (unsigned i = 0; i < sizeof one / sizeof *one; i++) {
		CHECK(idle_calc_blocked(&one[i].state, false) == 1u << one[i].block);
		test_state = one[i].state;
		test_state.pmic = true;
		test_state.next_ms = SLEEP_MIN_MS;
		CHECK(idle_calc_blocked(&test_state, true) == 1u << one[i].block);
	}
	test_state = (struct idle_state){ .cable = true, .next_ms = SLEEP_MIN_MS - 1 };
	CHECK(!idle_calc_blocked(&test_state, false));
	CHECK(idle_calc_blocked(&test_state, true) ==
	      (1u << BLOCK_SHORT | 1u << BLOCK_CABLE | 1u << BLOCK_PMIC));
	idle_block_names(idle_calc_blocked(&test_state, true), names, sizeof names);
	CHECK(!strcmp(names, "short cable no-pmic"));
	idle_block_names(0, names, sizeof names);
	CHECK(!strcmp(names, "nothing"));
	char small[6];
	idle_block_names(~0u, small, sizeof small);
	CHECK(!strcmp(small, "core1"));
}

static void sleep_time(void)
{
	CHECK(sleep_calc_secs(SLEEP_MIN_MS) == 2 && sleep_calc_secs(60000) == 59 &&
	      sleep_calc_secs(0) == 1);
	struct sleep_clock anchor = { 0 };
	CHECK(!sleep_calc_catch_up(&anchor, 1000, 5));
	sleep_anchor(&anchor, 1000, 500);
	CHECK(sleep_calc_catch_up(&anchor, 1060, 600) == 59900);
	CHECK(!sleep_calc_catch_up(&anchor, 1000, 1400) && !sleep_calc_catch_up(&anchor, 900, 600));
	uint32_t clock_ms = 500, real = 500;
	for (unsigned i = 0; i < 1000; i++) {
		sleep_anchor(&anchor, 1000 + real / 1000, clock_ms);
		real += 59617;
		clock_ms += sleep_calc_catch_up(&anchor, 1000 + real / 1000, clock_ms);
		CHECK(real - clock_ms < 1000 || clock_ms - real < 1000);
	}
	sleep_anchor(&anchor, 900000000, clock_ms);
	CHECK(sleep_calc_catch_up(&anchor, 900000060, clock_ms) == 60000);
	sleep_anchor(&anchor, 5000, 0xffffff00u);
	CHECK(sleep_calc_catch_up(&anchor, 5010, 0x00000100u) == 10000 - 0x200);
	CHECK(!sleep_calc_catch_up(&anchor, 5000 + 30 * 3600, 0xffffff00u));
}

static void thermistor(void)
{
	CHECK(batt_therm_calc_decidegrees(0) == 800);
	CHECK(batt_therm_calc_decidegrees(196) == 800);
	CHECK(batt_therm_calc_decidegrees(221) == 750);
	CHECK(batt_therm_calc_decidegrees(961) == 250);
	CHECK(batt_therm_calc_decidegrees(1541) == 0);
	CHECK(batt_therm_calc_decidegrees(1594) == -30);
	CHECK(batt_therm_calc_decidegrees(1834) == -199);
	CHECK(batt_therm_calc_decidegrees(1835) == -200);
	CHECK(batt_therm_calc_decidegrees(4095) == -200);
	/* Around the step back at 60 C. */
	CHECK(batt_therm_calc_decidegrees(346) == 614);
	CHECK(batt_therm_calc_decidegrees(350) == 610);
	CHECK(batt_therm_calc_decidegrees(351) == 597);
	for (uint32_t adc = 1; adc < 4096; adc++)
		CHECK(batt_therm_calc_decidegrees(adc) <= batt_therm_calc_decidegrees(adc - 1));

	CHECK(batt_therm_calc_mean((const uint16_t[]){ 900, 902, 904, 906, 4095, 0 }) == 903);
	CHECK(batt_therm_calc_mean((const uint16_t[]){ 7, 7, 7, 7, 7, 7 }) == 7);
}

static void charge_limits(void)
{
	struct batt_limit l = { .unread = 1 };
	CHECK(!batt_limit_step(&l, true, 250) && !l.unread);
	CHECK(!batt_limit_step(&l, true, 599));
	CHECK(batt_limit_step(&l, true, 600) && l.hot);
	CHECK(batt_limit_step(&l, true, 461));
	CHECK(batt_limit_step(&l, false, 250) && l.unread && l.hot);
	CHECK(batt_limit_step(&l, true, 500) && l.unread);
	CHECK(batt_limit_step(&l, true, 500) && !l.unread);
	CHECK(!batt_limit_step(&l, true, 460) && !l.hot);
	CHECK(!batt_limit_step(&l, true, -29));
	CHECK(batt_limit_step(&l, true, -30) && l.cold);
	CHECK(batt_limit_step(&l, true, -1));
	CHECK(!batt_limit_step(&l, true, 0) && !l.cold);
	CHECK(batt_limit_step(&l, false, 250) && !l.hot && !l.cold);
	CHECK(batt_limit_step(&l, true, 500) && l.unread);
	CHECK(batt_limit_step(&l, false, 250) && batt_limit_step(&l, true, 500));
	CHECK(!batt_limit_step(&l, true, 500));
	CHECK(batt_limit_step(&l, true, batt_therm_calc_decidegrees(0)) && l.hot);
	CHECK(batt_limit_step(&l, true, batt_therm_calc_decidegrees(4095)) && l.cold && !l.hot);
}

int main(void)
{
	rtc();
	straps();
	packets();
	replies();
	emmc_clocks();
	uart_clocks();
	spi_clocks();
	brightness();
	calibration();
	calibration_load();
	cpu_points();
	alarms();
	idle_blocks();
	sleep_time();
	thermistor();
	charge_limits();
	if (failures)
		printf("rinato_test: %d failures\n", failures);
	return failures != 0;
}
