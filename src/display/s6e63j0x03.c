#include <stdbool.h>
#include <string.h>
#include "s6e63j0x03.h"

#define MTP_SET3 0xd4
#define STEPS    5
#define POINTS   8
#define TOP      (POINTS - 1)
#define COLOURS  3
#define VREG     4301
#define VT_MAX   4
#define V255_MIN 0x80

/* For 10, 60, 120, 200 and 300 cd/m2. */
/* clang-format off */
static const uint8_t gamma[STEPS][S6E63J0X03_GAMMA_LEN] = {
	{ MTP_SET3, 0x00, 0x00, 0x00, 0x7f, 0x7f, 0x7f, 0x52, 0x6b, 0x6f, 0x26, 0x28, 0x2d, 0x28,
	  0x26, 0x27, 0x33, 0x34, 0x32, 0x36, 0x36, 0x35, 0x00, 0xab, 0x00, 0xae, 0x00, 0xbf },
	{ MTP_SET3, 0x00, 0x00, 0x00, 0x65, 0x7b, 0x7d, 0x5f, 0x67, 0x68, 0x2a, 0x28, 0x29, 0x28,
	  0x2a, 0x27, 0x31, 0x2f, 0x30, 0x34, 0x33, 0x34, 0x00, 0xd9, 0x00, 0xe4, 0x00, 0xf5 },
	{ MTP_SET3, 0x00, 0x00, 0x00, 0x3d, 0x66, 0x68, 0x69, 0x69, 0x69, 0x28, 0x28, 0x27, 0x28,
	  0x28, 0x27, 0x30, 0x2e, 0x2f, 0x31, 0x31, 0x30, 0x00, 0xf9, 0x01, 0x05, 0x01, 0x1b },
	{ MTP_SET3, 0x00, 0x00, 0x00, 0x2f, 0x4f, 0x51, 0x67, 0x65, 0x65, 0x29, 0x2a, 0x28, 0x27,
	  0x25, 0x26, 0x2d, 0x2c, 0x2c, 0x30, 0x30, 0x30, 0x01, 0x14, 0x01, 0x23, 0x01, 0x3b },
	{ MTP_SET3, 0x00, 0x00, 0x00, 0x38, 0x61, 0x64, 0x65, 0x63, 0x64, 0x28, 0x2a, 0x27, 0x26,
	  0x23, 0x25, 0x2b, 0x2b, 0x2a, 0x30, 0x2f, 0x30, 0x01, 0x2d, 0x01, 0x3f, 0x01, 0x57 },
};

/* Gray levels of the eight gamma points V0, V5, V15, V31, V63, V127, V191 and V255. */
static const uint8_t vref[POINTS] = { 0, 5, 15, 31, 63, 127, 191, 255 };
static const uint16_t reg_max[POINTS] = { 0x07, 0x7f, 0x7f, 0x3f, 0x3f, 0x3f, 0x3f, 0x1ff };
static const struct { uint16_t num, den; } fix[POINTS] = {
	{ 0, 1 }, { 0, 144 }, { 16, 144 }, { 64, 128 }, { 64, 128 }, { 64, 128 }, { 64, 128 },
	{ 0, 605 },
};
/* The vendor caps the V0 setting at 4, short of the table's end. */
static const int32_t vt_volt[VT_MAX + 1] = { 4301, 4137, 3974, 3810, 3178 };
static const int16_t v5_v15[9] = { 128, 256, 384, 512, 640, 717, 794, 870, 947 };

/* Gray level per step and point: the vendor's curve lookup, the same for every panel. */
static const uint8_t look[STEPS][TOP] = {
	{ 8, 9, 14, 15, 31, 46, 59 },
	{ 7, 10, 17, 32, 64, 96, 123 },
	{ 5, 13, 23, 46, 89, 128, 170 },
	{ 4, 14, 28, 55, 109, 161, 213 },
	{ 5, 15, 31, 63, 127, 191, 255 },
};
static const int8_t shift[STEPS][TOP][COLOURS] = {
	{ { 0, 0, 0 }, { -6, 0, 3 }, { -20, -20, -16 }, { 0 }, { 0 }, { 0 }, { 0, -1, 0 } },
	{ { 0, 0, 0 }, { 3, -3, -3 } },
	{ { 0, 0, 0 }, { 4, 0, -1 } },
	{ { 0, 0, 0 }, { 4, 1, 0 } },
	{ { 0 } },
};
/* clang-format on */

static uint8_t cal[STEPS][S6E63J0X03_GAMMA_LEN];
static bool calibrated;

static int32_t mix(int32_t a, int32_t b, int32_t f)
{
	return (a * 1024 - (a - b) * f) >> 10;
}

/* The vendor's voltage ratio tables are these, rounded; V255's is scaled by 4.3008 V. */
static int32_t ratio(unsigned p, int32_t g)
{
	int32_t de = fix[p].den;
	if (p == TOP)
		return (43008 * (de - g) + de * 5) / (de * 10);
	return ((g + fix[p].num) * 1024 + de / 2) / de;
}

static int32_t volt_at(const int32_t v[POINTS], unsigned gray)
{
	unsigned s = 0;
	while (vref[s] < gray)
		s++;
	if (vref[s] == gray)
		return v[s];
	unsigned span = vref[s] - vref[s - 1], k = gray - vref[s - 1];
	int32_t f = s == 2 ? v5_v15[k - 1] : (int32_t)((k * 1024 + span / 2) / span);
	return mix(v[s - 1], v[s], f);
}

static bool row(const uint16_t g[POINTS], const int32_t v[POINTS], int32_t vt, unsigned step,
		unsigned c, int32_t reg[POINTS])
{
	int32_t at[POINTS];
	for (unsigned p = 1; p < POINTS; p++)
		at[p] = volt_at(v, look[step][p - 1]);
	reg[0] = g[0];
	for (unsigned p = 1; p < POINTS; p++) {
		int32_t r;
		if (p == TOP) {
			r = (VREG - at[p]) * fix[p].den / VREG - fix[p].num;
		} else {
			int32_t below = at[p + 1] - vt;
			if (!below)
				return false;
			r = (at[p] - (p == 1 ? VREG : vt)) * fix[p].den / below - fix[p].num;
		}
		r += shift[step][p - 1][c];
		reg[p] = r < 0 ? 0 : r > reg_max[p] ? reg_max[p] : r;
	}
	return true;
}

static bool plausible(const uint8_t *mtp, uint16_t g[POINTS][COLOURS])
{
	for (unsigned p = 0, i = 0; p < POINTS; p++)
		for (unsigned c = 0; c < COLOURS; c++) {
			g[p][c] = p == TOP ? (uint16_t)(mtp[i] << 8 | mtp[i + 1]) : mtp[i];
			i += p == TOP ? 2 : 1;
			if (g[p][c] > reg_max[p] || (p == TOP && g[p][c] < V255_MIN))
				return false;
		}
	return true;
}

bool s6e63j0x03_calibrate(const uint8_t mtp[S6E63J0X03_MTP_LEN])
{
	uint16_t g[POINTS][COLOURS], gc[POINTS];
	int32_t v[COLOURS][POINTS], vt[COLOURS], reg[COLOURS][STEPS][POINTS];
	calibrated = false;
	if (!plausible(mtp, g))
		return false;
	for (unsigned c = 0; c < COLOURS; c++) {
		for (unsigned p = 0; p < POINTS; p++)
			gc[p] = g[p][c];
		vt[c] = vt_volt[gc[0] > VT_MAX ? VT_MAX : gc[0]];
		v[c][0] = VREG;
		v[c][TOP] = ratio(TOP, gc[TOP]);
		for (unsigned p = TOP - 1; p > 0; p--)
			v[c][p] = mix(vt[c], v[c][p + 1], ratio(p, gc[p]));
		for (unsigned s = 0; s < STEPS; s++)
			if (!row(gc, v[c], vt[c], s, c, reg[c][s]))
				return false;
	}
	for (unsigned s = 0; s < STEPS; s++) {
		uint8_t *o = cal[s];
		*o++ = MTP_SET3;
		for (unsigned p = 0; p < POINTS; p++)
			for (unsigned c = 0; c < COLOURS; c++) {
				if (p == TOP)
					*o++ = (uint8_t)(reg[c][s][p] >> 8);
				*o++ = (uint8_t)reg[c][s][p];
			}
	}
	calibrated = true;
	return true;
}

enum s6e63j0x03_cal s6e63j0x03_load(int (*key)(bool on),
				    int (*read)(uint8_t cmd, uint8_t *buf, unsigned n),
				    uint8_t mtp[S6E63J0X03_MTP_LEN])
{
	uint8_t again[S6E63J0X03_MTP_LEN];
	enum s6e63j0x03_cal r = S6E63J0X03_CAL_NO_KEY;
	if (!key(true)) {
		r = S6E63J0X03_CAL_NO_READ;
		if (read(MTP_SET3, mtp, S6E63J0X03_MTP_LEN) == S6E63J0X03_MTP_LEN &&
		    read(MTP_SET3, again, sizeof again) == S6E63J0X03_MTP_LEN)
			r = memcmp(mtp, again, sizeof again) ? S6E63J0X03_CAL_UNSTABLE :
							       S6E63J0X03_CAL_OK;
	}
	key(false);
	if (r == S6E63J0X03_CAL_OK && !s6e63j0x03_calibrate(mtp))
		r = S6E63J0X03_CAL_BAD;
	return r;
}

static unsigned step(uint8_t level)
{
	unsigned percent = (level * 100u + 127) / 255;
	return percent <= 20 ? 0 : percent <= 40 ? 1 : percent <= 60 ? 2 : percent <= 80 ? 3 : 4;
}

const uint8_t *s6e63j0x03_get_gamma(uint8_t level)
{
	return calibrated ? cal[step(level)] : gamma[step(level)];
}

uint8_t s6e63j0x03_get_white(uint8_t level, uint8_t rev)
{
	return rev >= S6E63J0X03_REV_DIMMED && step(level) == 0 ? 0x26 : 0xff;
}
