#include "ltr308.h"

uint32_t ltr308_count(const uint8_t b[3])
{
	return (uint32_t)(b[0] | b[1] << 8 | (b[2] & 0x0f) << 16);
}

int32_t ltr308_calc_lux(uint32_t count, uint16_t k)
{
	if (!k)
		return -1;
	/* 1500 times a 20-bit count fits. */
	uint32_t lux = (count & 0xfffff) * 1500 / k;
	return (int32_t)(lux > LTR308_LUX_MAX ? LTR308_LUX_MAX : lux);
}

/* The last byte is set once the block is written. */
uint16_t ltr308_cal_k(const uint8_t b[LTR308_CAL_LEN])
{
	return b[LTR308_CAL_LEN - 1] ? (uint16_t)(b[10] | b[11] << 8) : 0;
}
