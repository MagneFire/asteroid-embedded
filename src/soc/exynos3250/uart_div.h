#ifndef UART_DIV_H
#define UART_DIV_H
#include <stdbool.h>
#include <stdint.h>

uint32_t uart_calc_sclk_ratio(uint32_t src_hz, uint32_t max_hz, uint32_t *got);
bool uart_calc_baud_div(uint32_t clk_hz, uint32_t baud, uint32_t *ubrdiv, uint32_t *frac,
			uint32_t *got);
#endif
