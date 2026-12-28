#ifndef S6E63J0X03_H
#define S6E63J0X03_H
#include <stdbool.h>
#include <stdint.h>

#define S6E63J0X03_GAMMA_LEN  28
#define S6E63J0X03_REV_DIMMED 2
#define S6E63J0X03_MTP_LEN    27

enum s6e63j0x03_cal {
	S6E63J0X03_CAL_OK,
	S6E63J0X03_CAL_NO_KEY,
	S6E63J0X03_CAL_NO_READ,
	S6E63J0X03_CAL_UNSTABLE,
	S6E63J0X03_CAL_BAD,
};

bool s6e63j0x03_calibrate(const uint8_t mtp[S6E63J0X03_MTP_LEN]);
enum s6e63j0x03_cal s6e63j0x03_load(int (*key)(bool on),
				    int (*read)(uint8_t cmd, uint8_t *buf, unsigned len),
				    uint8_t mtp[S6E63J0X03_MTP_LEN]);
const uint8_t *s6e63j0x03_get_gamma(uint8_t level);
uint8_t s6e63j0x03_get_white(uint8_t level, uint8_t rev);
#endif
