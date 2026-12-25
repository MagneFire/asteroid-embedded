#include <stdio.h>
#include <string.h>
#include "sensors/light_ltr308.c"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static const struct board test_board = {
	.light_pins = { .i2c = { .bus = 1, .addr = 0x53 },
			.cal_part = "persist",
			.cal_path = "/sensors/sns.reg",
			.cal_off = 0x100,
			.cal_default = 100 },
};
const struct board *board = &test_board;

#define ALS_ENABLE 0x02

static uint8_t regs[0x20];
static bool absent, never_ready;
static unsigned resets, enables;
static uint32_t now, enabled_at, count;
static uint8_t sns_reg[0x200];
static int file_len = sizeof sns_reg;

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

int firmware_read_from(const char *part, const char *path, uint32_t off, void *buf, uint32_t len)
{
	CHECK(!strcmp(part, "persist") && !strcmp(path, "/sensors/sns.reg"));
	if (file_len < 0)
		return file_len;
	if (off >= (uint32_t)file_len)
		return 0;
	uint32_t n = (uint32_t)file_len - off < len ? (uint32_t)file_len - off : len;
	memcpy(buf, sns_reg + off, n);
	return (int)n;
}

int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	CHECK(bus == 1);
	return 0;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	CHECK(bus == 1 && addr == 0x53);
	if (absent)
		return -2;
	if (wn == 2 && rn == 0) {
		if (w[0] == REG_MAIN_CTRL && w[1] & MAIN_CTRL_SW_RESET) {
			memset(regs, 0, sizeof regs);
			regs[REG_PART_ID] = PART_ID;
			resets++;
			return 0;
		}
		if (w[0] == REG_MAIN_CTRL && w[1] & ALS_ENABLE &&
		    !(regs[REG_MAIN_CTRL] & ALS_ENABLE)) {
			enabled_at = now;
			enables++;
		}
		regs[w[0]] = w[1];
		return 0;
	}
	if (wn == 1 && rn) {
		bool on = regs[REG_MAIN_CTRL] & ALS_ENABLE;
		bool done = on && !never_ready && now - enabled_at >= 200;
		if (w[0] == REG_MAIN_STATUS) {
			CHECK(rn == 1);
			r[0] = done ? STATUS_ALS_DATA : 0;
			return 0;
		}
		if (w[0] == REG_ALS_DATA_0) {
			CHECK(rn == 3 && on);
			CHECK(regs[REG_ALS_MEAS_RATE] == 0x12 &&
			      regs[REG_ALS_GAIN] == LTR308_GAIN_18X);
			uint32_t c = done ? count : 0;
			r[0] = (uint8_t)c;
			r[1] = (uint8_t)(c >> 8);
			r[2] = (uint8_t)(c >> 16) | 0xf0; /* the top nibble is not data */
			return 0;
		}
		memcpy(r, &regs[w[0]], rn);
		return 0;
	}
	return -1;
}

static void test_sum(void)
{
	static const uint8_t b[3] = { 0x56, 0x34, 0xf2 };
	CHECK(ltr308_count(b) == 0x23456);
	static const uint8_t full[3] = { 0xff, 0xff, 0xff };
	CHECK(ltr308_count(full) == 0xfffff);

	CHECK(ltr308_lux(0, 495) == 0);
	CHECK(ltr308_lux(33, 495) == 100);
	CHECK(ltr308_lux(1000, 100) == 15000);
	CHECK(ltr308_lux(10808, 495) == 32751);
	CHECK(ltr308_lux(10809, 495) == LTR308_LUX_MAX);
	CHECK(ltr308_lux(0xfffff, 1) == LTR308_LUX_MAX);
	CHECK(ltr308_lux(1000, 0) == -1);

	static const uint8_t ray[LTR308_CAL_LEN] = { 0x19, 0x3c, 0x0a, 0x00, 0x2c, 0x01, 0xc8,
						     0x00, 0x64, 0x00, 0xef, 0x01, 0x01, 0x06 };
	CHECK(ltr308_cal_k(ray) == 495);
	uint8_t unset[LTR308_CAL_LEN];
	memcpy(unset, ray, sizeof unset);
	unset[LTR308_CAL_LEN - 1] = 0;
	CHECK(ltr308_cal_k(unset) == 0);
}

static void test_driver(void)
{
	static const uint8_t block[LTR308_CAL_LEN] = { 0x19, 0x3c, 0x0a, 0x00, 0x2c, 0x01, 0xc8,
						       0x00, 0x64, 0x00, 0xef, 0x01, 0x01, 0x06 };
	memcpy(sns_reg + 0x100, block, sizeof block);

	absent = true;
	CHECK(!ltr308_init());
	absent = false;
	regs[REG_PART_ID] = 0xa1;
	CHECK(!ltr308_init());
	regs[REG_PART_ID] = PART_ID;
	CHECK(ltr308_init());
	CHECK(resets == 1 && cal_factor == 495);
	CHECK(!regs[REG_MAIN_CTRL]);
	CHECK(ltr308_finish() == -1);

	count = 330;
	ltr308_start();
	CHECK(regs[REG_MAIN_CTRL] == MAIN_CTRL_ON);
	uint32_t before = now;
	CHECK(ltr308_finish() == 1000);
	CHECK(now - before >= CONVERSION_MS);
	CHECK(!regs[REG_MAIN_CTRL]);

	count = 0;
	ltr308_start();
	CHECK(ltr308_finish() == 0);
	count = 0x7ffff;
	ltr308_start();
	CHECK(ltr308_finish() == LTR308_LUX_MAX);

	never_ready = true;
	ltr308_start();
	CHECK(ltr308_finish() == -1);
	CHECK(!regs[REG_MAIN_CTRL]);
	never_ready = false;

	count = 330;
	ltr308_keep(true);
	unsigned n = enables;
	CHECK(regs[REG_MAIN_CTRL] == MAIN_CTRL_ON);
	before = now;
	ltr308_start();
	CHECK(ltr308_finish() == -1);
	CHECK(now == before);
	never_ready = true;
	now += CONVERSION_MS;
	CHECK(ltr308_finish() == -1);
	never_ready = false;
	CHECK(ltr308_finish() == 1000);
	count = 33;
	CHECK(ltr308_finish() == 100);
	CHECK(enables == n);
	ltr308_keep(false);
	CHECK(!regs[REG_MAIN_CTRL]);

	sns_reg[0x10d] = 0;
	CHECK(ltr308_init() && cal_factor == 100);
	file_len = -2;
	CHECK(ltr308_init() && cal_factor == 100);
	file_len = 0x105;
	CHECK(ltr308_init() && cal_factor == 100);
	file_len = sizeof sns_reg;
	sns_reg[0x10d] = 6;
	CHECK(ltr308_init() && cal_factor == 495);
}

static char said[128];

static void say(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(said, sizeof said, fmt, ap);
	va_end(ap);
}

int main(void)
{
	test_sum();
	test_driver();
	light_ltr308.command("", say);
	CHECK(!strcmp(said, "light: ltr308 raw 33, K 495, lux 100, kept 0\n"));
	if (!failures)
		printf("ltr308: ok\n");
	return failures != 0;
}
