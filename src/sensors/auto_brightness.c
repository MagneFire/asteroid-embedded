/* mce's automatic brightness with AsteroidOS's curves for smelt. A curve
 * goes up in steps; the lux has to fall a tenth of a step below the one
 * it came from before the brightness drops. */
#include "auto_brightness.h"

#define PROFILES 21
#define STEPS    AUTO_BRIGHTNESS_STEPS

/* clang-format off */
static const uint16_t limits[PROFILES][STEPS] = {
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 417, 496, 591, 703, 837, 996, 1186, 1412, 1681, 2000 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 416, 493, 585, 694, 823, 976, 1158, 1373, 1629, 1932 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 414, 490, 579, 684, 809, 956, 1130, 1336, 1579, 1866 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 413, 486, 573, 675, 795, 936, 1103, 1299, 1531, 1803 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 411, 483, 567, 665, 781, 917, 1076, 1264, 1483, 1741 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 410, 480, 561, 656, 768, 898, 1051, 1229, 1438, 1682 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 409, 476, 555, 647, 755, 880, 1026, 1196, 1394, 1625 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 407, 473, 549, 638, 742, 861, 1001, 1163, 1351, 1569 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 406, 470, 544, 630, 729, 844, 977, 1131, 1310, 1516 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 404, 466, 538, 621, 716, 826, 954, 1100, 1269, 1464 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 403, 463, 533, 612, 704, 809, 931, 1070, 1230, 1414 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 402, 460, 527, 604, 692, 793, 908, 1041, 1193, 1366 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 400, 457, 522, 596, 680, 777, 887, 1013, 1156, 1320 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 399, 454, 516, 587, 669, 761, 866, 985, 1121, 1275 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 397, 451, 511, 579, 657, 745, 845, 958, 1086, 1231 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 396, 447, 506, 571, 646, 730, 824, 932, 1053, 1189 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 395, 444, 500, 564, 635, 715, 805, 906, 1021, 1149 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 393, 441, 495, 556, 624, 700, 786, 882, 989, 1110 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 392, 438, 490, 548, 613, 686, 767, 857, 959, 1072 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 391, 435, 485, 541, 602, 671, 748, 834, 929, 1035 },
	{ 1, 2, 4, 6, 11, 19, 34, 61, 109, 195, 350, 389, 432, 480, 533, 592, 658, 730, 811, 901, 1000 },
};
/* clang-format on */

/* clang-format off */
static const uint8_t levels[PROFILES][STEPS] = {
	{ 1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 20, 28, 36, 44, 52, 60, 68, 76, 84, 92, 100 },
	{ 1, 4, 6, 8, 10, 12, 15, 17, 19, 21, 23, 31, 39, 47, 54, 62, 70, 77, 85, 93, 100 },
	{ 1, 4, 6, 9, 11, 14, 16, 19, 21, 24, 26, 34, 41, 49, 56, 63, 71, 78, 86, 93, 100 },
	{ 2, 5, 8, 11, 13, 16, 19, 21, 24, 27, 29, 37, 44, 51, 58, 65, 72, 79, 86, 93, 100 },
	{ 2, 5, 8, 11, 14, 17, 20, 23, 26, 29, 32, 39, 46, 53, 60, 66, 73, 80, 87, 94, 100 },
	{ 2, 6, 9, 12, 16, 19, 22, 26, 29, 32, 35, 42, 48, 55, 61, 68, 74, 81, 87, 94, 100 },
	{ 3, 7, 10, 14, 17, 21, 24, 28, 31, 35, 38, 45, 51, 57, 63, 69, 76, 82, 88, 94, 100 },
	{ 3, 7, 11, 15, 19, 22, 26, 30, 34, 38, 41, 47, 53, 59, 65, 71, 77, 83, 89, 95, 100 },
	{ 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 50, 56, 61, 67, 72, 78, 84, 89, 95, 100 },
	{ 4, 9, 13, 17, 22, 26, 30, 35, 39, 43, 47, 53, 58, 63, 69, 74, 79, 85, 90, 95, 100 },
	{ 5, 10, 14, 19, 23, 28, 32, 37, 41, 46, 50, 55, 60, 65, 70, 75, 80, 85, 90, 95, 100 },
	{ 6, 11, 16, 21, 25, 30, 35, 39, 44, 49, 53, 58, 63, 68, 72, 77, 82, 86, 91, 96, 100 },
	{ 7, 12, 17, 22, 27, 32, 37, 42, 47, 52, 56, 61, 65, 70, 74, 78, 83, 87, 92, 96, 100 },
	{ 8, 14, 19, 24, 29, 34, 39, 44, 49, 54, 59, 64, 68, 72, 76, 80, 84, 88, 92, 96, 100 },
	{ 10, 16, 21, 26, 31, 36, 42, 47, 52, 57, 62, 66, 70, 74, 78, 81, 85, 89, 93, 97, 100 },
	{ 11, 17, 22, 28, 33, 38, 44, 49, 55, 60, 65, 69, 72, 76, 79, 83, 86, 90, 93, 97, 100 },
	{ 13, 19, 24, 30, 35, 41, 46, 52, 57, 63, 68, 72, 75, 78, 81, 84, 88, 91, 94, 97, 100 },
	{ 15, 21, 27, 32, 38, 43, 49, 55, 60, 66, 71, 74, 77, 80, 83, 86, 89, 92, 95, 98, 100 },
	{ 18, 24, 30, 35, 41, 46, 52, 58, 63, 69, 74, 77, 80, 82, 85, 87, 90, 93, 95, 98, 100 },
	{ 21, 27, 33, 38, 44, 49, 55, 61, 66, 72, 77, 80, 82, 84, 87, 89, 91, 94, 96, 98, 100 },
	{ 25, 31, 36, 42, 47, 53, 58, 64, 69, 75, 80, 82, 84, 86, 88, 90, 92, 94, 96, 98, 100 },
};
/* clang-format on */

static int32_t limit(int profile, int step)
{
	return step < 0 ? 0 : step < STEPS ? limits[profile][step] : INT32_MAX;
}

static int32_t min32(int32_t a, int32_t b)
{
	return a < b ? a : b;
}

void auto_brightness_reset(struct auto_brightness *a)
{
	a->n_samples = 0;
	a->fresh = true;
}

void auto_brightness_add(struct auto_brightness *a, int32_t lux, uint32_t now)
{
	a->now = now;
	int32_t sorted[AUTO_BRIGHTNESS_WINDOW];
	if (a->n_samples == AUTO_BRIGHTNESS_WINDOW) {
		for (unsigned i = 1; i < a->n_samples; i++)
			a->window[i - 1] = a->window[i];
		a->n_samples--;
	}
	a->window[a->n_samples++] = lux;
	for (unsigned i = 0; i < a->n_samples; i++) {
		unsigned j = i;
		for (; j && sorted[j - 1] > a->window[i]; j--)
			sorted[j] = sorted[j - 1];
		sorted[j] = a->window[i];
	}
	a->lux = sorted[a->n_samples / 2];
	a->have_lux = true;
}

int auto_brightness_update_percent(struct auto_brightness *state, int setting)
{
	if (!state->have_lux)
		return setting;
	int profile = ((setting - 1) * (PROFILES - 1) + 49) / 99;
	profile = profile < 0 ? 0 : profile >= PROFILES ? PROFILES - 1 : profile;
	const struct lux_hysteresis *h = state->hysteresis;
	if (state->have_level && state->profile == profile &&
	    !(h && state->fresh && state->n_samples)) {
		int out = state->lux > state->lux_high ? 1 : state->lux < state->lux_low ? -1 : 0;
		if (!out) {
			state->out = 0;
			return state->level;
		}
		if (h) {
			if (out != state->out) {
				state->out = out;
				state->out_t = state->now;
			}
			if (state->now - state->out_t < (out > 0 ? h->brighten_ms : h->darken_ms))
				return state->level;
		}
	}
	int step = 0;
	while (step < STEPS && state->lux >= limits[profile][step])
		step++;
	int32_t below2 = limit(profile, step - 2), below = limit(profile, step - 1),
		above = limit(profile, step);
	state->have_level = true;
	state->profile = profile;
	const uint8_t (*curve)[STEPS] = state->levels ? state->levels : levels;
	state->level = step < STEPS ? curve[profile][step] : 100;
	if (h) {
		int band = 0;
		while (band < LUX_HYSTERESIS_BANDS - 1 && state->lux >= h->lux[band])
			band++;
		state->lux_low =
			state->lux - (int32_t)((int64_t)state->lux * h->darken[band] / 1000);
		state->lux_high =
			state->lux + (int32_t)((int64_t)state->lux * h->brighten[band] / 1000);
		state->out = 0;
		if (state->n_samples)
			state->fresh = false;
		return state->level;
	}
	state->lux_low = below - min32(below - below2, above - below) / 10;
	state->lux_high = above;
	return state->level;
}
