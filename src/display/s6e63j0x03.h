#ifndef S6E63J0X03_H
#define S6E63J0X03_H
#include <stdint.h>

#define S6E63J0X03_GAMMA_LEN  28
#define S6E63J0X03_REV_DIMMED 2

const uint8_t *s6e63j0x03_gamma(uint8_t level);
uint8_t s6e63j0x03_white(uint8_t level, uint8_t rev);
#endif
