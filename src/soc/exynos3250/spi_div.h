#ifndef SPI_DIV_H
#define SPI_DIV_H
#include <stdbool.h>
#include <stdint.h>

bool spi_calc_clk_div(uint32_t src_hz, uint32_t rate_hz, uint32_t *ratio, uint32_t *pre,
		      uint32_t *got);
#endif
