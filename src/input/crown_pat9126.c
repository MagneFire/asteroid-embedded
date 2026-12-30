#include "asteroid.h"
#include "board/board.h"

#define PINS     (board->crown_pins)
#define BUS      (PINS.i2c.bus)
#define ADDR     (PINS.i2c.addr)
#define BUS_HZ   100000
#define POWER_MS 20
#define RESET_MS 1

#define REG_PID          0x00
#define PID              0x31
#define REG_MOTION       0x02
#define REG_DELTA_X      0x03
#define REG_DELTA_Y      0x04
#define REG_SLEEP        0x05
#define REG_CONFIG       0x06
#define REG_WRITE_PROT   0x09
#define REG_SLEEP2_FREQ  0x0b
#define REG_RES_X        0x0d
#define REG_RES_Y        0x0e
#define REG_DELTA_XY_HI  0x12
#define REG_ORIENTATION  0x19
#define REG_AE           0x2b
#define REG_NY_MIN       0x2d
#define REG_VOLTAGE      0x4b
#define REG_MODE         0x7c
#define REG_BANK         0x7f
#define MOTION           0x80
#define RESET            0x97
#define UNPROTECT        0x5a
#define RES_X_DEFAULT    0xff
#define DATA_12BIT       0x04
#define LOW_VOLTAGE      0x04
#define MODE_DRIVE       0x82
#define MODE_OPEN_DRAIN  0x80
#define SLEEP_WAKE       0xa0
#define SLEEP2_FORCE     0xbc
#define SLEEP2_FREQ      0x10
#define WRITE_RETRIES    5
#define MOTION_READS_MAX 8

static const uint8_t bank1_regs[] = { 0x2b, 0x2c, 0x30, 0x38 };
static const uint8_t bank1_awake[] = { 0xae, 0x97, 0xac, 0x01 };
static const uint8_t bank1_asleep[] = { 0x00, 0x00, 0x00, 0xf1 };

static uint8_t res_x = RES_X_DEFAULT;
static bool ready, asleep;
static volatile bool pending;
static uint32_t irqs, errors;

static int rd(uint8_t reg, uint8_t *v)
{
	int ret = i2c_reg_read(BUS, ADDR, reg, v, 1);
	if (ret)
		errors++;
	return ret;
}

static int wr(uint8_t reg, uint8_t v)
{
	int ret = i2c_reg_write(BUS, ADDR, reg, v);
	if (ret)
		errors++;
	return ret;
}

static bool wr_check(uint8_t reg, uint8_t v)
{
	for (unsigned i = 0; i <= WRITE_RETRIES; i++) {
		uint8_t back = 0;
		if (wr(reg, v) || rd(reg, &back))
			return false;
		if (back == v)
			return true;
	}
	return false;
}

static int hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	c |= 0x20;
	return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static int ots_res_x(const char *ots)
{
	if (!ots || ots[0] != '1' || ots[1] != 'x')
		return -1;
	int hi = hex_digit(ots[2]), lo = hi < 0 ? -1 : hex_digit(ots[3]);
	return lo < 0 ? -1 : hi << 4 | lo;
}

static int16_t delta12(uint8_t lo, uint8_t hi4)
{
	int16_t d = (int16_t)((hi4 & 0x0f) << 8 | lo);
	return d & 0x800 ? (int16_t)(d - 0x1000) : d;
}

static bool bank1(const uint8_t *v)
{
	if (wr(REG_BANK, 1))
		return false;
	bool ok = true;
	for (unsigned i = 0; ok && i < ARRAY_SIZE(bank1_regs); i++)
		ok = wr_check(bank1_regs[i], v[i]);
	if (wr(REG_BANK, 0))
		return false;
	delay_ms(1);
	return ok;
}

/* Reading the motion out clears the line. */
static bool motion_on(void)
{
	if (!wr_check(REG_MODE, MODE_DRIVE))
		return false;
	delay_ms(1);
	uint8_t junk;
	if (rd(REG_MOTION, &junk) || rd(REG_DELTA_X, &junk) || rd(REG_DELTA_Y, &junk) ||
	    rd(REG_DELTA_XY_HI, &junk))
		return false;
	return bank1(bank1_awake) && wr_check(REG_SLEEP, SLEEP_WAKE);
}

static bool motion_off(void)
{
	if (!wr_check(REG_MODE, MODE_OPEN_DRAIN) || !bank1(bank1_asleep) ||
	    !wr_check(REG_SLEEP2_FREQ, SLEEP2_FREQ))
		return false;
	return !wr(REG_SLEEP, SLEEP2_FORCE);
}

static bool start_up(void)
{
	if (wr(REG_BANK, 0))
		return false;
	(void)!i2c_reg_write(BUS, ADDR, REG_CONFIG, RESET);
	delay_ms(RESET_MS);
	return wr_check(REG_WRITE_PROT, UNPROTECT) && wr_check(REG_RES_X, res_x) &&
	       wr_check(REG_RES_Y, 0) && wr_check(REG_ORIENTATION, DATA_12BIT) &&
	       wr_check(REG_VOLTAGE, LOW_VOLTAGE) && wr_check(REG_MODE, MODE_DRIVE) &&
	       wr_check(REG_AE, 0x6d) && wr_check(REG_NY_MIN, 0) && motion_on() &&
	       wr_check(REG_WRITE_PROT, 0);
}

static void supply(uint8_t ldo, uint32_t uv)
{
	if (ldo && regulator_enable(ldo, uv))
		log_printf("crown: l%u on not acknowledged\n", ldo);
}

static void motion(unsigned pin)
{
	gpio_irq_disable(PINS.irq);
	irqs++;
	pending = true;
}

static bool pat9126_init(void)
{
	gpio_config(PINS.irq, 0, GPIO_INPUT, GPIO_PULL_UP, 2);
	supply(PINS.vdd_ldo, PINS.vdd_uv);
	supply(PINS.vddio_ldo, PINS.vddio_uv);
	delay_ms(POWER_MS);
	supply(PINS.vld_ldo, PINS.vld_uv);
	delay_ms(POWER_MS);
	if (i2c_init(BUS, PINS.i2c.sda, PINS.i2c.scl, PINS.i2c.func, BUS_HZ)) {
		log_printf("crown: no i2c\n");
		return false;
	}
	const char *ots = boot_get_arg("androidboot.ots=");
	int cal = ots_res_x(ots);
	res_x = cal < 0 ? RES_X_DEFAULT : (uint8_t)cal;
	uint8_t pid = 0;
	if (rd(REG_PID, &pid) || pid != PID) {
		log_printf("crown: pat9126 not found (pid %02x)\n", pid);
		return false;
	}
	if (!start_up()) {
		log_printf("crown: pat9126 start-up writes failed\n");
		return false;
	}
	ready = true;
	gpio_irq_config(PINS.irq, GPIO_IRQ_LEVEL_LOW, motion);
	if (PINS.mpm)
		wake_pin_set(PINS.mpm, WAKE_PIN_LOW);
	gpio_irq_enable(PINS.irq);
	log_printf("crown: pat9126, resolution %02x (%s %s)\n", res_x,
		   cal < 0 ? "default, ots" : "ots", ots ? ots : "none");
	return true;
}

static int32_t pat9126_poll(void)
{
	if (!ready || !pending)
		return 0;
	pending = false;
	int32_t counts = 0;
	uint8_t m = 0;
	for (unsigned i = 0; i < MOTION_READS_MAX && !rd(REG_MOTION, &m) && (m & MOTION); i++) {
		uint8_t x = 0, y = 0, hi = 0;
		if (rd(REG_DELTA_X, &x) || rd(REG_DELTA_Y, &y) || rd(REG_DELTA_XY_HI, &hi))
			break;
		counts += delta12(x, hi >> 4);
	}
	gpio_irq_ack(PINS.irq);
	gpio_irq_set_enabled(PINS.irq, !asleep);
	return asleep ? 0 : counts;
}

static void pat9126_asleep(bool on)
{
	if (!ready || on == asleep)
		return;
	asleep = on;
	gpio_irq_disable(PINS.irq);
	if (PINS.mpm)
		wake_pin_set(PINS.mpm, on ? WAKE_PIN_OFF : WAKE_PIN_LOW);
	bool ok = wr_check(REG_WRITE_PROT, UNPROTECT) && (on ? motion_off() : motion_on()) &&
		  wr_check(REG_WRITE_PROT, 0);
	if (!ok)
		log_printf("crown: pat9126 %s failed\n", on ? "suspend" : "resume");
	pending = false;
	if (!on) {
		gpio_irq_ack(PINS.irq);
		gpio_irq_enable(PINS.irq);
	}
}

static void pat9126_stats(uint32_t *n_irqs, uint32_t *n_errors)
{
	*n_irqs = irqs;
	*n_errors = errors;
}

const struct crown_driver crown_pat9126 = { .init = pat9126_init,
					    .poll = pat9126_poll,
					    .set_asleep = pat9126_asleep,
					    .stats = pat9126_stats };
