/* The BMP280 barometer on narwhal's I2C1, with the compass, read one
 * forced conversion at a time. */
#ifndef BMP280_H
#define BMP280_H
#include <stdbool.h>
#include <stdint.h>

/* Starts a conversion; false while the chip does not answer or is not
 * there. The first one asks for its ID and calibration, again until it
 * answers. */
bool bmp280_start(void);
/* The conversion started last in 1/4096 hPa, once done; false until then. */
bool bmp280_read(int32_t *pressure);
void bmp280_status(say_fn say);

/* The datasheet's 64-bit compensation, from the raw readings and the
 * chip's calibration: pressure in 1/256 Pa, 0 for a calibration that
 * would divide by zero. */
struct bmp280_calib {
	uint16_t t1;
	int16_t t2, t3;
	uint16_t p1;
	int16_t p2, p3, p4, p5, p6, p7, p8, p9;
};

void bmp280_calib_parse(const uint8_t raw[24], struct bmp280_calib *calib);
uint32_t bmp280_compensate(const struct bmp280_calib *calib, int32_t adc_t, int32_t adc_p);
#endif
