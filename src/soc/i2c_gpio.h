#ifndef I2C_GPIO_H
#define I2C_GPIO_H
#include <stdint.h>

#define I2C_GPIO_STRETCH_US 2000

struct i2c_gpio {
	uint8_t sda, scl;
	uint8_t half_us;
};

#define I2C_GPIO_NACK_ADDR (-1)
#define I2C_GPIO_NACK_DATA (-2)
#define I2C_GPIO_REFUSED   (-3)
#define I2C_GPIO_STUCK     (-5)

int i2c_gpio_setup(struct i2c_gpio *bus, unsigned sda, unsigned scl, uint32_t bus_hz);
int i2c_gpio_xfer(const struct i2c_gpio *bus, uint8_t addr, const uint8_t *write_buf,
		  unsigned write_len, uint8_t *read_buf, unsigned read_len);
#endif
