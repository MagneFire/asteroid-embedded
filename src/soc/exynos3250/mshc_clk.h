#ifndef MSHC_CLK_H
#define MSHC_CLK_H
#include <stdint.h>

uint32_t mshc_calc_pre_ratio(uint32_t src_hz, uint32_t max_hz, uint32_t *got);
uint32_t mshc_calc_clkdiv(uint32_t in_hz, uint32_t want_hz, uint32_t *got);
#endif
