#include "spi_div.h"

#define SCLK_MAX_HZ 100000000u

bool spi_calc_clk_div(uint32_t src_hz, uint32_t hz, uint32_t *ratio, uint32_t *pre, uint32_t *got)
{
	if (!src_hz || !hz)
		return false;
	uint32_t r = (src_hz - 1) / SCLK_MAX_HZ + 1;
	if (r > 16)
		return false;
	uint64_t per = (uint64_t)hz * 2 * r, p = (src_hz + per - 1) / per;
	if (p > 256)
		return false;
	*ratio = r - 1;
	*pre = (uint32_t)p - 1;
	*got = (uint32_t)(src_hz / (2 * r * p));
	return true;
}
