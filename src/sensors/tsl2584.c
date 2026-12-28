/* The vendor's sums for the sensor behind smelt's ink: the larger of two
 * linear mixes of the channels, over 128 at 1x gain and 1024 at 8x. */
#include "tsl2584.h"

#define LOW_TO_HIGH_LUX 200
#define HIGH_TO_LOW_LUX 100
#define HIGH_LUX_DEN    128
#define LOW_LUX_DEN     (HIGH_LUX_DEN * 8)
#define MIN_LUX         2
#define RECOVER_C0      200

int32_t tsl2584_calc_lux(enum tsl2584_mode mode, uint16_t ch0, uint16_t ch1,
			 const uint16_t coeff[4])
{
	int32_t den = mode == TSL2584_LOW_LUX ? LOW_LUX_DEN : HIGH_LUX_DEN;
	int32_t lux1 = (coeff[0] * (int32_t)ch0 - coeff[1] * (int32_t)ch1) / den;
	int32_t lux2 = (coeff[2] * (int32_t)ch0 - coeff[3] * (int32_t)ch1) / den;
	int32_t lux = lux1 < lux2 ? lux2 : lux1;
	if (lux < 0 && mode == TSL2584_LOW_LUX && ch0 > RECOVER_C0)
		return TSL2584_OVERRANGE;
	return lux < MIN_LUX ? MIN_LUX : lux;
}

enum tsl2584_mode tsl2584_next_mode(enum tsl2584_mode mode, int32_t lux)
{
	if (mode == TSL2584_LOW_LUX)
		return lux == TSL2584_OVERRANGE || lux >= LOW_TO_HIGH_LUX ? TSL2584_HIGH_LUX : mode;
	return lux < HIGH_TO_LOW_LUX ? TSL2584_LOW_LUX : mode;
}
