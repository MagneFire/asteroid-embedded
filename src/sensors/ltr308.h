#ifndef LTR308_H
#define LTR308_H
#include <stdint.h>

#define LTR308_GAIN_18X  4
#define LTR308_RES_19BIT 1

#define LTR308_LUX_MAX 32752
#define LTR308_CAL_LEN 14

uint32_t ltr308_count(const uint8_t raw[3]);
int32_t ltr308_calc_lux(uint32_t count, uint16_t k);
uint16_t ltr308_cal_k(const uint8_t record[LTR308_CAL_LEN]);
#endif
