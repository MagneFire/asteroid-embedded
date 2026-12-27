#include <stdio.h>
#include <string.h>
#include "input/crown_pat9126.c"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static const struct board test_board = {
	.crown_pins = { .i2c = { .bus = 5, .sda = 16, .scl = 17, .func = 2, .addr = 0x75 },
			.irq = 27,
			.mpm = 9,
			.vdd_ldo = 14,
			.vdd_uv = 1800000,
			.vddio_ldo = 16,
			.vddio_uv = 1800000,
			.vld_ldo = 18,
			.vld_uv = 3300000 },
};
const struct board *board = &test_board;

static uint8_t regs[2][0x80];
static int16_t queue_x[64], queue_y[64];
static unsigned queued, head;
static bool absent, irq_on, mpm_on, line_low;
static unsigned resets, sticky_misses, ldos_on;
static uint32_t now;

static uint8_t *reg(uint8_t r)
{
	return &regs[r == 0x7f ? 0 : regs[0][0x7f] & 1][r];
}

static void load(void)
{
	if (head == queued) {
		regs[0][REG_MOTION] = 0;
		line_low = false;
		return;
	}
	uint16_t x = (uint16_t)queue_x[head] & 0xfff, y = (uint16_t)queue_y[head] & 0xfff;
	head++;
	regs[0][REG_MOTION] = MOTION;
	regs[0][REG_DELTA_X] = (uint8_t)x;
	regs[0][REG_DELTA_Y] = (uint8_t)y;
	regs[0][REG_DELTA_XY_HI] = (uint8_t)((x >> 8) << 4 | y >> 8);
	line_low = true;
}

static void turn(int16_t x, int16_t y)
{
	queue_x[queued] = x;
	queue_y[queued] = y;
	queued++;
	if (!line_low)
		load();
	if (irq_on)
		motion(PINS.irq);
}

uint32_t time_ms(void)
{
	return now;
}

void delay_ms(uint32_t ms)
{
	now += ms;
}

void log_printf(const char *fmt, ...)
{
}

static const char *ots;

const char *boot_arg(const char *key)
{
	CHECK(!strcmp(key, "androidboot.ots="));
	return ots;
}

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	CHECK((regulator == 14 || regulator == 16) ? voltage_uv == 1800000 :
						     regulator == 18 && voltage_uv == 3300000);
	ldos_on |= 1u << regulator;
	return 0;
}

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
	CHECK(n == 27 && dir == GPIO_INPUT);
}

void gpio_irq_config(unsigned n, unsigned type, void (*fn)(unsigned n))
{
	CHECK(n == 27 && type == GPIO_IRQ_LEVEL_LOW && fn == motion);
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	irq_on = enabled;
	if (enabled && line_low)
		motion(gpio);
}

void gpio_irq_ack(unsigned n)
{
}

void wake_pin(unsigned pin, bool on, bool high)
{
	CHECK(pin == 9 && !high);
	mpm_on = on;
}

int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	CHECK(bus == 5 && sda == 16 && scl == 17 && func == 2);
	CHECK(ldos_on == (1u << 14 | 1u << 16 | 1u << 18));
	return 0;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	CHECK(bus == 5 && addr == 0x75 && wn && w[0] < 0x80);
	if (absent)
		return -2;
	uint8_t *p = reg(w[0]);
	if (wn == 2) {
		bool bank0 = !(regs[0][0x7f] & 1);
		if (bank0 && w[0] == REG_CONFIG && w[1] == RESET) {
			memset(regs, 0, sizeof(regs));
			regs[0][REG_PID] = PID;
			resets++;
		} else if (w[0] == 0x7f || (bank0 && w[0] == REG_WRITE_PROT) ||
			   regs[0][REG_WRITE_PROT] == UNPROTECT) {
			if (sticky_misses && w[0] != 0x7f) {
				sticky_misses--;
				return 0;
			}
			*p = w[1];
		}
		return 0;
	}
	CHECK(rn == 1);
	r[0] = *p;
	if (p == &regs[0][REG_DELTA_XY_HI])
		load();
	return 0;
}

int main(void)
{
	CHECK(delta12(0x00, 0x0) == 0);
	CHECK(delta12(0x7f, 0x0) == 127);
	CHECK(delta12(0x80, 0x0) == 128);
	CHECK(delta12(0xff, 0x7) == 2047);
	CHECK(delta12(0x00, 0x8) == -2048);
	CHECK(delta12(0xff, 0xf) == -1);
	CHECK(delta12(0x80, 0xf) == -128);
	CHECK(delta12(0x7f, 0xf) == -129);
	CHECK(delta12(0x34, 0xf2) == 0x234);

	CHECK(ots_res_x("1x74") == 0x74 && ots_res_x("1xA0") == 0xa0 && ots_res_x("1x00") == 0);
	CHECK(ots_res_x(NULL) < 0 && ots_res_x("0") < 0 && ots_res_x("0x74") < 0);
	CHECK(ots_res_x("1") < 0 && ots_res_x("1x") < 0 && ots_res_x("1x7") < 0 &&
	      ots_res_x("1x7g") < 0 && ots_res_x("1y74") < 0);

	absent = true;
	CHECK(!pat9126_init());
	absent = false;
	regs[0][REG_PID] = 0x30;
	CHECK(!pat9126_init());
	CHECK(pat9126_poll() == 0);

	regs[0][REG_PID] = PID;
	sticky_misses = 1;
	CHECK(pat9126_init());
	CHECK(resets == 1);
	CHECK(regs[0][REG_RES_X] == RES_X_DEFAULT && regs[0][REG_ORIENTATION] == DATA_12BIT);
	CHECK(regs[0][REG_VOLTAGE] == LOW_VOLTAGE && regs[0][REG_MODE] == MODE_DRIVE);
	CHECK(regs[0][REG_SLEEP] == SLEEP_WAKE && regs[0][REG_WRITE_PROT] == 0);
	CHECK(regs[1][0x2b] == 0xae && regs[1][0x38] == 0x01 && regs[0][0x7f] == 0);
	CHECK(irq_on && mpm_on);

	CHECK(pat9126_poll() == 0);

	turn(5, 40);
	CHECK(!irq_on && pending);
	CHECK(pat9126_poll() == 5);
	CHECK(irq_on && !pending);
	turn(-3, -1);
	CHECK(pat9126_poll() == -3);

	turn(300, 0);
	CHECK(pat9126_poll() == 300);
	turn(-2048, 0);
	CHECK(pat9126_poll() == -2048);

	irq_on = false;
	turn(100, 0);
	turn(-30, 0);
	turn(7, 0);
	gpio_irq_enable(PINS.irq);
	CHECK(pat9126_poll() == 77);
	CHECK(regs[0][REG_MOTION] == 0 && !line_low);

	irq_on = false;
	for (int i = 0; i < 10; i++)
		turn(1, 0);
	gpio_irq_enable(PINS.irq);
	CHECK(pat9126_poll() == MOTION_READS_MAX);
	CHECK(pending);
	CHECK(pat9126_poll() == 2);

	pat9126_asleep(true);
	CHECK(!irq_on && !mpm_on);
	CHECK(regs[0][REG_SLEEP] == SLEEP2_FORCE && regs[0][REG_MODE] == MODE_OPEN_DRAIN);
	CHECK(regs[0][REG_SLEEP2_FREQ] == SLEEP2_FREQ && regs[1][0x38] == 0xf1);
	CHECK(regs[0][REG_WRITE_PROT] == 0 && regs[0][0x7f] == 0);
	turn(9, 0);
	CHECK(pat9126_poll() == 0);

	pat9126_asleep(false);
	CHECK(irq_on && mpm_on && !line_low);
	CHECK(regs[0][REG_SLEEP] == SLEEP_WAKE && regs[0][REG_MODE] == MODE_DRIVE);
	CHECK(regs[1][0x2b] == 0xae && regs[0][REG_WRITE_PROT] == 0);
	CHECK(pat9126_poll() == 0);
	turn(-12, 0);
	CHECK(pat9126_poll() == -12);

	uint32_t n_irqs, n_errors;
	pat9126_stats(&n_irqs, &n_errors);
	CHECK(n_irqs > 0 && n_errors == 1);

	ots = "1x74";
	CHECK(pat9126_init());
	CHECK(regs[0][REG_RES_X] == 0x74 && regs[0][REG_RES_Y] == 0);

	if (failures)
		printf("%d failures\n", failures);
	return failures != 0;
}
