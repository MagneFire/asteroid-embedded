#include "mshc_clk.h"

uint32_t mshc_calc_pre_ratio(uint32_t src_hz, uint32_t max_hz, uint32_t *got)
{
	uint32_t d = max_hz ? (uint32_t)(((uint64_t)src_hz + max_hz - 1) / max_hz) : 256;
	d = d < 1 ? 1 : d > 256 ? 256 : d;
	*got = src_hz / d;
	return d - 1;
}

uint32_t mshc_calc_clkdiv(uint32_t in_hz, uint32_t want_hz, uint32_t *got)
{
	if (want_hz >= in_hz) {
		*got = in_hz;
		return 0;
	}
	uint32_t div =
		want_hz ? (uint32_t)(((uint64_t)in_hz + 2ull * want_hz - 1) / (2ull * want_hz)) :
			  255;
	div = div > 255 ? 255 : div;
	*got = in_hz / (2 * div);
	return div;
}
