#include "spi_div.h"

#define SCLK_MAX_HZ 100000000u

bool spi_calc_clk_div(uint32_t src_hz, uint32_t want_hz, uint32_t *ratio, uint32_t *pre,
		      uint32_t *got)
{
	if (!src_hz || !want_hz)
		return false;
	uint32_t ratio_div = (src_hz - 1) / SCLK_MAX_HZ + 1;
	if (ratio_div > 16)
		return false;
	uint64_t per = (uint64_t)want_hz * 2 * ratio_div, pre_div = (src_hz + per - 1) / per;
	if (pre_div > 256)
		return false;
	*ratio = ratio_div - 1;
	*pre = (uint32_t)pre_div - 1;
	*got = (uint32_t)(src_hz / (2 * ratio_div * pre_div));
	return true;
}
