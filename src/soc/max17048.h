#ifndef MAX17048_H
#define MAX17048_H
#include <stdbool.h>
#include <stdint.h>

#define MAX17048_ADDR      0x36
#define MAX17048_VCELL     0x02
#define MAX17048_SOC       0x04
#define MAX17048_MODE      0x06
#define MAX17048_VERSION   0x08
#define MAX17048_CONFIG    0x0c
#define MAX17048_CRATE     0x16
#define MAX17048_STATUS    0x1a
#define MAX17048_STATUS_RI 0x0100

/* Percentages in 0.1 %, the RCOMP changes per degree from 20 C in 1/1000. */
struct max17048_cell {
	uint8_t rcomp, rcomp_charging;
	int16_t soc_min;
	uint16_t soc_max, soc_max_margin;
	int16_t temp_hot, temp_cold;
};

uint32_t max17048_calc_mv(uint16_t vcell);
uint32_t max17048_calc_soc01(uint16_t soc);
uint32_t max17048_calc_percent(const struct max17048_cell *cell, uint32_t soc01, uint32_t soc_max);
uint32_t max17048_calc_full_max(const struct max17048_cell *cell, uint32_t soc01);
/* Positive while discharging. */
int32_t max17048_calc_crate_ua(uint16_t crate, uint16_t mah);
uint8_t max17048_calc_rcomp(const struct max17048_cell *cell, bool charging, int degrees);
bool max17048_is_sane(uint16_t version, uint16_t status, uint32_t voltage_mv);
#endif
