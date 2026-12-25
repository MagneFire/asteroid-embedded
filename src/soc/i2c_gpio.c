#include "asteroid.h"
#include "soc/i2c_gpio.h"

#define CLEAR_CLOCKS 9

static void line(unsigned pin, bool high)
{
	if (high) {
		gpio_config(pin, 0, GPIO_INPUT, GPIO_PULL_UP, 2);
	} else {
		gpio_set(pin, 0);
		gpio_config(pin, 0, GPIO_OUTPUT, GPIO_PULL_UP, 2);
	}
}

static void half(const struct i2c_gpio *b)
{
	delay_us(b->half_us);
}

static bool scl_high(const struct i2c_gpio *b)
{
	line(b->scl, true);
	uint32_t t0 = time_us();
	while (!gpio_get(b->scl))
		if (time_us() - t0 > I2C_GPIO_STRETCH_US)
			return false;
	return true;
}

static bool start(const struct i2c_gpio *b)
{
	line(b->sda, true);
	half(b);
	if (!scl_high(b))
		return false;
	half(b);
	line(b->sda, false);
	half(b);
	line(b->scl, false);
	return true;
}

static void stop(const struct i2c_gpio *b)
{
	line(b->sda, false);
	half(b);
	scl_high(b);
	half(b);
	line(b->sda, true);
	half(b);
}

static int bit_out(const struct i2c_gpio *b, bool v)
{
	line(b->sda, v);
	half(b);
	if (!scl_high(b))
		return I2C_GPIO_STUCK;
	half(b);
	line(b->scl, false);
	return 0;
}

static int bit_in(const struct i2c_gpio *b)
{
	line(b->sda, true);
	half(b);
	if (!scl_high(b))
		return I2C_GPIO_STUCK;
	int v = (int)gpio_get(b->sda);
	half(b);
	line(b->scl, false);
	return v;
}

static int byte_out(const struct i2c_gpio *b, uint8_t v)
{
	for (int i = 7; i >= 0; i--) {
		int ret = bit_out(b, (v >> i) & 1);
		if (ret)
			return ret;
	}
	return bit_in(b);
}

static int byte_in(const struct i2c_gpio *b, uint8_t *v, bool ack)
{
	uint8_t x = 0;
	for (int i = 0; i < 8; i++) {
		int bit = bit_in(b);
		if (bit < 0)
			return bit;
		x = (uint8_t)(x << 1 | (unsigned)bit);
	}
	*v = x;
	return bit_out(b, !ack);
}

int i2c_gpio_setup(struct i2c_gpio *b, unsigned sda, unsigned scl, uint32_t bus_hz)
{
	uint32_t half_us = bus_hz ? 500000u / bus_hz : 5;
	if (half_us < 1)
		half_us = 1;
	else if (half_us > 255)
		half_us = 255;
	*b = (struct i2c_gpio){ (uint8_t)sda, (uint8_t)scl, (uint8_t)half_us };
	line(b->sda, true);
	if (!scl_high(b))
		return I2C_GPIO_STUCK;
	for (unsigned i = 0; i < CLEAR_CLOCKS && !gpio_get(b->sda); i++) {
		line(b->scl, false);
		half(b);
		if (!scl_high(b))
			return I2C_GPIO_STUCK;
		half(b);
	}
	line(b->scl, false);
	half(b);
	stop(b);
	return gpio_get(b->sda) && gpio_get(b->scl) ? 0 : I2C_GPIO_STUCK;
}

int i2c_gpio_xfer(const struct i2c_gpio *b, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r,
		  unsigned rn)
{
	if (!wn && !rn)
		return I2C_GPIO_REFUSED;
	int ret = 0;
	if (wn) {
		if (!start(b))
			return I2C_GPIO_STUCK;
		ret = byte_out(b, (uint8_t)(addr << 1));
		if (ret)
			goto out_addr;
		for (unsigned i = 0; i < wn; i++) {
			ret = byte_out(b, w[i]);
			if (ret) {
				ret = ret < 0 ? ret : I2C_GPIO_NACK_DATA;
				goto out;
			}
		}
	}
	if (rn) {
		if (!start(b))
			return I2C_GPIO_STUCK;
		ret = byte_out(b, (uint8_t)(addr << 1 | 1));
		if (ret)
			goto out_addr;
		for (unsigned i = 0; i < rn; i++) {
			ret = byte_in(b, &r[i], i + 1 < rn);
			if (ret)
				goto out;
		}
	}
	goto out;
out_addr:
	ret = ret < 0 ? ret : I2C_GPIO_NACK_ADDR;
out:
	stop(b);
	return ret;
}
