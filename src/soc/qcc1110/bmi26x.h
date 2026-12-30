/* The BMI26x motion sensor on the SPI master. It needs a configuration of
 * about 4 KB after each power-up, which the AP sends in pieces. */
#ifndef BMI26X_H
#define BMI26X_H
#include <stdbool.h>
#include <stdint.h>

#define BMI26X_ACCEL_PER_G 8192

enum bmi26x_mode {
	BMI26X_OFF,
	BMI26X_ACCEL,  /* 25 Hz */
	BMI26X_MOTION, /* 50 Hz, with the gyroscope */
};

/* Device axes. */
struct bmi26x_sample {
	int16_t accel[3], gyro[3];
};

int bmi26x_init(void) __attribute__((warn_unused_result));
uint8_t bmi26x_get_id(void);
/* Whether it has its configuration. */
bool bmi26x_is_ready(void);
/* The pieces come in order from offset 0. */
int bmi26x_load_config(unsigned offset, const uint8_t *data, unsigned length)
	__attribute__((warn_unused_result));
int bmi26x_set_mode(enum bmi26x_mode mode) __attribute__((warn_unused_result));
/* False without a new sample. */
bool bmi26x_take_sample(struct bmi26x_sample *sample) __attribute__((warn_unused_result));
int bmi26x_read_reg(uint8_t reg, uint8_t *buf, unsigned length) __attribute__((warn_unused_result));
int bmi26x_write_reg(uint8_t reg, const uint8_t *data, unsigned length)
	__attribute__((warn_unused_result));
#endif
