#include "uart_div.h"

uint32_t uart_calc_sclk_ratio(uint32_t src_hz, uint32_t max_hz, uint32_t *got)
{
	uint32_t d = max_hz ? (uint32_t)(((uint64_t)src_hz + max_hz - 1) / max_hz) : 16;
	d = d < 1 ? 1 : d > 16 ? 16 : d;
	*got = src_hz / d;
	return d - 1;
}

bool uart_calc_baud_div(uint32_t clk_hz, uint32_t baud, uint32_t *ubrdiv, uint32_t *frac,
			uint32_t *got)
{
	if (!baud)
		return false;
	uint64_t n = ((uint64_t)clk_hz + baud / 2) / baud;
	if (n < 32 || n / 16 - 1 > 0xffff)
		return false;
	uint32_t real = (uint32_t)(clk_hz / n);
	uint32_t off = real > baud ? real - baud : baud - real;
	if (off > baud / 33)
		return false;
	*ubrdiv = (uint32_t)(n / 16 - 1);
	*frac = (uint32_t)(n % 16);
	*got = real;
	return true;
}
