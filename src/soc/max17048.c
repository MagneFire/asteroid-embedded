#include "soc/max17048.h"

uint32_t max17048_calc_mv(uint16_t vcell)
{
	return (uint32_t)(vcell >> 4) * 125 / 100;
}

/* SOC counts 1/512 % with a custom model. */
#define SOC_COUNTS 512

uint32_t max17048_calc_soc01(uint16_t soc)
{
	return (uint32_t)soc * 10 / SOC_COUNTS;
}

uint32_t max17048_calc_percent(const struct max17048_cell *cell, uint32_t soc01, uint32_t soc_max)
{
	int32_t min = cell->soc_min, count = (int32_t)soc01;
	if (count < min || (int32_t)soc_max <= min)
		return 0;
	int32_t percent = (count - min) * 100 / ((int32_t)soc_max - min);
	return percent > 100 ? 100 : (uint32_t)percent;
}

uint32_t max17048_calc_full_max(const struct max17048_cell *cell, uint32_t soc01)
{
	uint32_t lowest = cell->soc_max - cell->soc_max_margin,
		 highest = cell->soc_max + cell->soc_max_margin;
	uint32_t full = soc01 < lowest ? lowest : soc01 > highest ? highest : soc01;
	return full * 99 / 100;
}

/* 0.208 %/h a count at 1/256 % SOC, charging positive. */
int32_t max17048_calc_crate_ua(uint16_t crate, uint16_t mah)
{
	return (int32_t)(-(int64_t)(int16_t)crate * 208 * 256 * mah / (100 * SOC_COUNTS));
}

uint8_t max17048_calc_rcomp(const struct max17048_cell *cell, bool charging, int degrees)
{
	int diff = degrees - 20, per = diff > 0 ? cell->temp_hot : cell->temp_cold;
	int rcomp = (charging ? cell->rcomp_charging : cell->rcomp) + diff * per / 1000;
	return (uint8_t)(rcomp < 0 ? 0 : rcomp > 255 ? 255 : rcomp);
}

bool max17048_is_sane(uint16_t version, uint16_t status, uint32_t voltage_mv)
{
	return (version & 0xfff0) == 0x0010 && !(status & MAX17048_STATUS_RI) &&
	       voltage_mv > 2500 && voltage_mv < 4500;
}
