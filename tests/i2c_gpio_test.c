#include <stdio.h>
#include <string.h>
#include "check.h"
#include "soc/i2c_gpio.h"

#define SDA   5
#define SCL   6
#define SLAVE 0x25

static bool out_level[2], out_on[2];
static bool slave_sda_low;
static int stretch;
static bool stuck;
static uint32_t now_us;

static enum {
	IDLE,
	ADDR,
	ACK,
	RX,
	TX,
	MACK
} st;

static unsigned bits, rx_n, nack_after = 99;
static uint8_t sh, ptr, regs[256];
static bool reading, master_ack;

static unsigned idx(unsigned pin)
{
	return pin == SCL;
}

static bool wire_sda(void)
{
	return !(out_on[0] && !out_level[0]) && !slave_sda_low;
}

static bool wire_scl(void)
{
	return !(out_on[1] && !out_level[1]);
}

static void drive_bit(void)
{
	slave_sda_low = !((sh >> (7 - bits)) & 1);
}

static void bus_changed(bool sda0, bool scl0)
{
	bool sda = wire_sda(), scl = wire_scl();
	if (scl0 && scl && sda0 && !sda) {
		st = ADDR;
		bits = 0;
		sh = 0;
		rx_n = 0;
		return;
	}
	if (scl0 && scl && !sda0 && sda) {
		st = IDLE;
		slave_sda_low = false;
		return;
	}
	if (!scl0 && scl) {
		if (st == ADDR || st == RX) {
			sh = (uint8_t)(sh << 1 | sda);
			bits++;
		} else if (st == MACK) {
			master_ack = !sda;
		}
		return;
	}
	if (!(scl0 && !scl))
		return;
	switch (st) {
	case ADDR:
	case RX:
		if (bits < 8)
			break;
		if (st == ADDR) {
			if (sh >> 1 != SLAVE) {
				st = IDLE;
				break;
			}
			reading = sh & 1;
		} else {
			if (rx_n >= nack_after) {
				st = IDLE;
				break;
			}
			if (rx_n++ == 0)
				ptr = sh;
			else
				regs[ptr++] = sh;
		}
		slave_sda_low = true;
		st = ACK;
		break;
	case ACK:
		slave_sda_low = false;
		bits = 0;
		sh = 0;
		if (reading) {
			sh = regs[ptr++];
			st = TX;
			drive_bit();
		} else {
			st = RX;
		}
		break;
	case TX:
		if (++bits < 8) {
			drive_bit();
		} else {
			slave_sda_low = false;
			st = MACK;
		}
		break;
	case MACK:
		if (master_ack) {
			sh = regs[ptr++];
			bits = 0;
			st = TX;
			drive_bit();
		} else {
			st = IDLE;
		}
		break;
	case IDLE:
		break;
	}
}

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
	bool sda0 = wire_sda(), scl0 = wire_scl();
	out_on[idx(n)] = dir == GPIO_OUTPUT;
	bus_changed(sda0, scl0);
}

void gpio_set(unsigned n, unsigned v)
{
	bool sda0 = wire_sda(), scl0 = wire_scl();
	out_level[idx(n)] = v;
	bus_changed(sda0, scl0);
}

unsigned gpio_get(unsigned n)
{
	if (n == SDA)
		return wire_sda();
	if (stuck)
		return 0;
	if (wire_scl() && stretch > 0) {
		stretch--;
		return 0;
	}
	return wire_scl();
}

void delay_us(uint32_t us)
{
	now_us += us;
}

uint32_t time_us(void)
{
	return now_us += 10;
}

int main(void)
{
	struct i2c_gpio b;
	CHECK(i2c_gpio_setup(&b, SDA, SCL, 100000) == 0);
	CHECK(b.half_us == 5);
	CHECK(st == IDLE);

	uint8_t w[3] = { 0x10, 0xab, 0xcd };
	CHECK(i2c_gpio_xfer(&b, SLAVE, w, 3, NULL, 0) == 0);
	CHECK(regs[0x10] == 0xab && regs[0x11] == 0xcd);
	CHECK(st == IDLE && wire_sda() && wire_scl());

	uint8_t r[2] = { 0 };
	CHECK(i2c_gpio_xfer(&b, SLAVE, w, 1, r, 2) == 0);
	CHECK(r[0] == 0xab && r[1] == 0xcd);
	CHECK(st == IDLE && wire_sda() && wire_scl());

	CHECK(i2c_gpio_xfer(&b, SLAVE + 1, w, 1, r, 2) == I2C_GPIO_NACK_ADDR);
	CHECK(wire_sda() && wire_scl());

	nack_after = 2;
	CHECK(i2c_gpio_xfer(&b, SLAVE, w, 3, NULL, 0) == I2C_GPIO_NACK_DATA);
	nack_after = 99;
	CHECK(wire_sda() && wire_scl());

	stretch = 3;
	regs[0x20] = 0x5a;
	w[0] = 0x20;
	CHECK(i2c_gpio_xfer(&b, SLAVE, w, 1, r, 1) == 0);
	CHECK(r[0] == 0x5a);
	CHECK(stretch == 0);

	stuck = true;
	CHECK(i2c_gpio_xfer(&b, SLAVE, w, 1, r, 1) == I2C_GPIO_STUCK);
	CHECK(i2c_gpio_setup(&b, SDA, SCL, 100000) == I2C_GPIO_STUCK);
	stuck = false;

	/* A slave left in the middle of sending a 0 holds the data line. */
	regs[0x30] = 0x00;
	ptr = 0x30;
	sh = regs[ptr++];
	bits = 0;
	st = TX;
	drive_bit();
	CHECK(!wire_sda());
	CHECK(i2c_gpio_setup(&b, SDA, SCL, 400000) == 0);
	CHECK(b.half_us == 1);
	CHECK(st == IDLE && wire_sda() && wire_scl());

	CHECK(i2c_gpio_xfer(&b, SLAVE, NULL, 0, NULL, 0) == I2C_GPIO_REFUSED);

	if (failures)
		printf("i2c_gpio_test: %d failures\n", failures);
	return failures != 0;
}
