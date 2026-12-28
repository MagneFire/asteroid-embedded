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

uint32_t max17048_calc_percent(const struct max17048_cell *c, uint32_t soc01, uint32_t soc_max)
{
	int32_t min = c->soc_min, v = (int32_t)soc01;
	if (v < min || (int32_t)soc_max <= min)
		return 0;
	int32_t s = (v - min) * 100 / ((int32_t)soc_max - min);
	return s > 100 ? 100 : (uint32_t)s;
}

uint32_t max17048_calc_full_max(const struct max17048_cell *c, uint32_t soc01)
{
	uint32_t lo = c->soc_max - c->soc_max_margin, hi = c->soc_max + c->soc_max_margin;
	uint32_t v = soc01 < lo ? lo : soc01 > hi ? hi : soc01;
	return v * 99 / 100;
}

/* 0.208 %/h a count at 1/256 % SOC, charging positive. */
int32_t max17048_calc_crate_ua(uint16_t crate, uint16_t mah)
{
	return (int32_t)(-(int64_t)(int16_t)crate * 208 * 256 * mah / (100 * SOC_COUNTS));
}

uint8_t max17048_calc_rcomp(const struct max17048_cell *c, bool charging, int degrees)
{
	int diff = degrees - 20, per = diff > 0 ? c->temp_hot : c->temp_cold;
	int rcomp = (charging ? c->rcomp_charging : c->rcomp) + diff * per / 1000;
	return (uint8_t)(rcomp < 0 ? 0 : rcomp > 255 ? 255 : rcomp);
}

bool max17048_is_sane(uint16_t version, uint16_t status, uint32_t mv)
{
	return (version & 0xfff0) == 0x0010 && !(status & MAX17048_STATUS_RI) && mv > 2500 &&
	       mv < 4500;
}
