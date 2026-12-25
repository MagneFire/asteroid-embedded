#include "asteroid.h"
#include "soc/i2c_gpio.h"

#define IICCON  0x00
#define IICSTAT 0x04
#define IICADD  0x08
#define IICDS   0x0c
#define IICLC   0x10

#define CON_ACKEN   BIT(7)
#define CON_DIV512  BIT(6)
#define CON_IRQEN   BIT(5)
#define CON_PEND    BIT(4)
#define STAT_MRX    (2u << 6)
#define STAT_MTX    (3u << 6)
#define STAT_START  BIT(5) /* written: start, read: busy */
#define STAT_TXRXEN BIT(4)
#define STAT_ARB    BIT(3)
#define STAT_NOACK  BIT(0)
#define LC_FILTER   BIT(2)
#define OWN_ADDR    0x10

#define HW_BUSES    8
#define BYTE_US     5000
#define IDLE_US     5000
#define FIRST_TRIES 3
#define ACLK100_DEF 100000000u

struct bus {
	bool ready, worked;
	uint8_t sda, scl, func;
	uint32_t speed_hz, con;
};

static struct bus buses[HW_BUSES + 1];
static struct i2c_gpio gpio_bus;

static uint32_t rd(unsigned n, uint32_t reg)
{
	return readl(I2C_BASE(n) + reg);
}

static void wr(unsigned n, uint32_t reg, uint32_t v)
{
	writel(v, I2C_BASE(n) + reg);
}

static uint32_t aclk100_hz(void)
{
	uint32_t hz = cmu_mpll_pre_hz() / ((readl(CMU_DIV_TOP) >> 4 & 0xf) + 1);
	return hz < 10000000 || hz > 200000000 ? ACLK100_DEF : hz;
}

static uint32_t clock_con(uint32_t in, uint32_t hz, uint32_t *got)
{
	uint32_t divs = in / hz, div1 = divs > 16 * 16 ? 512 : 16;
	divs = (divs + div1 - 1) / div1;
	divs = divs < 1 ? 1 : divs > 16 ? 16 : divs;
	*got = in / (divs * div1);
	return (divs - 1) | (div1 == 512 ? CON_DIV512 : 0);
}

static void hw_pins(const struct bus *b)
{
	gpio_config(b->sda, b->func, GPIO_INPUT, GPIO_PULL_UP, 2);
	gpio_config(b->scl, b->func, GPIO_INPUT, GPIO_PULL_UP, 2);
}

static void hw_setup(unsigned n, struct bus *b, bool say)
{
	uint32_t in = aclk100_hz(), got;
	b->con = clock_con(in, b->speed_hz, &got) | CON_IRQEN;
	writel(readl(CMU_GATE_IP_PERIL) | GATE_I2C(n), CMU_GATE_IP_PERIL);
	wr(n, IICCON, 0);
	wr(n, IICSTAT, 0);
	wr(n, IICADD, OWN_ADDR);
	wr(n, IICCON, b->con);
	/* SDA held 100 ns past the clock edge, in steps of 5 input clocks. */
	uint32_t delay = (in / 1000000 * 100 / 1000 + 4) / 5;
	wr(n, IICLC, (delay > 3 ? 3 : delay) | LC_FILTER);
	if (say)
		log_printf("i2c%u: controller at %lu Hz from %lu Hz, con %02lx\n", n, got, in,
			   b->con);
}

int i2c_init(unsigned n, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	if (n >= ARRAY_SIZE(buses) || !bus_hz)
		return I2C_REFUSED;
	struct bus *b = &buses[n];
	if (b->ready && b->speed_hz == bus_hz)
		return 0;
	b->sda = (uint8_t)sda;
	b->scl = (uint8_t)scl;
	b->func = (uint8_t)func;
	b->speed_hz = bus_hz;
	b->ready = true;
	if (n == I2C_GPIO_BUS) {
		int ret = i2c_gpio_setup(&gpio_bus, sda, scl, bus_hz);
		if (ret)
			log_printf("i2c%u: bus stuck on pins %u/%u (%d)\n", n, sda, scl, ret);
		return 0;
	}
	hw_pins(b);
	hw_setup(n, b, true);
	return 0;
}

void i2c_resume(void)
{
	for (unsigned bus_index = 0; bus_index < HW_BUSES; bus_index++)
		if (buses[bus_index].ready)
			hw_setup(bus_index, &buses[bus_index], false);
}

static bool wait_pend(unsigned n)
{
	uint32_t t0 = time_us();
	while (!(rd(n, IICCON) & CON_PEND))
		if (time_us() - t0 > BYTE_US)
			return false;
	return true;
}

static void resume(unsigned n, uint32_t con)
{
	wr(n, IICCON, con & ~CON_PEND);
}

/* The start goes out as the pending bit is cleared. */
static int message(unsigned n, const struct bus *b, uint32_t mode, uint8_t addr_byte)
{
	wr(n, IICSTAT, mode | STAT_TXRXEN);
	wr(n, IICDS, addr_byte);
	delay_us(1);
	wr(n, IICSTAT, mode | STAT_TXRXEN | STAT_START);
	resume(n, b->con | CON_ACKEN);
	if (!wait_pend(n))
		return -5;
	uint32_t stat = rd(n, IICSTAT);
	if (stat & STAT_ARB)
		return -4;
	return stat & STAT_NOACK ? -1 : 0;
}

static void hw_stop(unsigned n, uint32_t mode)
{
	wr(n, IICSTAT, mode | STAT_TXRXEN);
	resume(n, rd(n, IICCON));
	uint32_t t0 = time_us();
	while (rd(n, IICSTAT) & STAT_START)
		if (time_us() - t0 > IDLE_US)
			break;
	wr(n, IICSTAT, 0);
}

/* A slave may hold the data line after a timeout. */
static void hw_recover(unsigned n, struct bus *b)
{
	struct i2c_gpio g;
	i2c_gpio_setup(&g, b->sda, b->scl, b->speed_hz);
	hw_pins(b);
	hw_setup(n, b, false);
}

static int hw_xfer(unsigned n, struct bus *b, uint8_t addr, const uint8_t *w, unsigned wn,
		   uint8_t *r, unsigned rn)
{
	uint32_t t0 = time_us();
	while (rd(n, IICSTAT) & STAT_START) {
		if (time_us() - t0 > IDLE_US) {
			hw_recover(n, b);
			return -6;
		}
	}
	uint32_t mode = STAT_MTX;
	int ret = 0;
	if (wn) {
		ret = message(n, b, STAT_MTX, (uint8_t)(addr << 1));
		for (unsigned i = 0; !ret && i < wn; i++) {
			wr(n, IICDS, w[i]);
			delay_us(1);
			resume(n, rd(n, IICCON));
			if (!wait_pend(n))
				ret = -5;
			else if (rd(n, IICSTAT) & STAT_NOACK)
				ret = -2;
		}
	}
	if (!ret && rn) {
		mode = STAT_MRX;
		ret = message(n, b, STAT_MRX, (uint8_t)(addr << 1 | 1));
		for (unsigned i = 0; !ret && i < rn; i++) {
			uint32_t con = rd(n, IICCON);
			con = i + 1 < rn ? con | CON_ACKEN : con & ~CON_ACKEN;
			resume(n, con);
			if (!wait_pend(n))
				ret = -5;
			else
				r[i] = (uint8_t)rd(n, IICDS);
		}
	}
	hw_stop(n, mode);
	if (ret == -5)
		hw_recover(n, b);
	else if (ret == -4)
		hw_setup(n, b, false);
	return ret;
}

int i2c_xfer(unsigned n, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	if (n >= ARRAY_SIZE(buses) || !buses[n].ready || (!wn && !rn))
		return I2C_REFUSED;
	struct bus *b = &buses[n];
	if (n == I2C_GPIO_BUS)
		return i2c_gpio_xfer(&gpio_bus, addr, w, wn, r, rn);
	for (unsigned i = 1;; i++) {
		int ret = hw_xfer(n, b, addr, w, wn, r, rn);
		if (!ret || ret == -2)
			b->worked = true;
		if (b->worked || ret == -1 || i == FIRST_TRIES)
			return ret;
	}
}
