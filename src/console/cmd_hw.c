#include <string.h>
#include "asteroid.h"
#include "console.h"

#ifndef SOC_SIM
static void cmd_mem(const char *args)
{
	uint32_t addr, words = 1, val;
	if (!console_parse_num(&args, 16, &addr)) {
		console_say("usage: mem <hex addr> [words | = <hex word>]\n");
		return;
	}
	addr &= ~3u;
	args = console_skip_spaces(args);
	if (*args == '=') {
		args++;
		if (!console_parse_num(&args, 16, &val) || *console_skip_spaces(args)) {
			console_say("usage: mem <hex addr> = <hex word>\n");
			return;
		}
		writel(val, addr);
		console_say("%08lx: %08lx\n", addr, readl(addr));
		return;
	}
	if (*args && !console_parse_num(&args, 0, &words)) {
		console_say("usage: mem <hex addr> [words | = <hex word>]\n");
		return;
	}
	if (words > 1024)
		words = 1024;
	for (uint32_t i = 0; i < words; i++) {
		if (i % 4 == 0)
			console_say("%08lx:", addr + i * 4);
		console_say(" %08lx", readl(addr + i * 4));
		if (i % 4 == 3 || i + 1 == words)
			console_say("\n");
	}
}
#endif

static void cmd_pmic(const char *args)
{
	uint32_t addr, count = 1, val;
	if (!console_parse_num(&args, 16, &addr) || addr > PMIC_ADDR_MAX) {
		console_say("usage: pmic <hex addr> [bytes | = <hex byte>]\n");
		return;
	}
	args = console_skip_spaces(args);
	if (*args == '=') {
		args++;
		if (!console_parse_num(&args, 16, &val) || val > 255 ||
		    *console_skip_spaces(args)) {
			console_say("usage: pmic <hex addr> = <hex byte>\n");
			return;
		}
		pmic_write(addr, (uint8_t)val);
		console_say("%05lx: %02x\n", addr, pmic_read(addr));
		return;
	}
	if (*args && !console_parse_num(&args, 0, &count)) {
		console_say("usage: pmic <hex addr> [bytes | = <hex byte>]\n");
		return;
	}
	if (count > 256)
		count = 256;
	for (uint32_t i = 0; i < count; i++) {
		if (i % 16 == 0)
			console_say("%05lx:", addr + i);
		console_say(" %02x", pmic_read(addr + i));
		if (i % 16 == 15 || i + 1 == count)
			console_say("\n");
	}
}

/* A regulator on at a voltage in uV, or off. */
static void cmd_ldo(const char *args)
{
	uint32_t n, uv;
	if (!console_parse_num(&args, 10, &n)) {
		console_say("usage: ldo <n> <uV> | off\n");
		return;
	}
	args = console_skip_spaces(args);
	if (console_parse_word(&args, "off")) {
		console_say("ldo %lu off: %d\n", n, regulator_disable(n));
		return;
	}
	if (!console_parse_num(&args, 10, &uv)) {
		console_say("usage: ldo <n> <uV> | off\n");
		return;
	}
	console_say("ldo %lu %lu uV: %d\n", n, uv, regulator_enable(n, uv));
}

/* One pin: its configuration word, as the SoC has it, and level, or
 * made an output at a level. */
static void cmd_gpio(const char *args)
{
	uint32_t n, v;
	if (!console_parse_num(&args, 0, &n) || n >= GPIO_COUNT) {
		console_say("usage: gpio <pin> [= 0|1]\n");
		return;
	}
	args = console_skip_spaces(args);
	if (*args == '=') {
		args++;
		if (!console_parse_num(&args, 0, &v) || v > 1 || *console_skip_spaces(args)) {
			console_say("usage: gpio <pin> = 0|1\n");
			return;
		}
		gpio_config(n, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
		gpio_set(n, v);
	}
	console_say("gpio %lu: cfg %08lx level %u\n", n, gpio_raw_config(n), gpio_get(n));
}

#ifdef PMIC_VADC
/* One VADC channel, raw and in mV at the ADC input: the 0.625 and 1.25 V
 * references calibrate it. Divided inputs (VBAT_SNS, VSYS: 1/3) are not
 * scaled here. */
static void cmd_vadc(const char *args)
{
	uint32_t chan;
	if (!console_parse_num(&args, 0, &chan) || chan > 255) {
		console_say("usage: vadc <channel>\n");
		return;
	}
	int c625 = pmic_vadc_raw(9, 0), c1250 = pmic_vadc_raw(10, 0),
	    raw = pmic_vadc_raw((uint8_t)chan, 2);
	if (c625 < 0 || c1250 <= c625 || raw < 0) {
		console_say("vadc: no reading (%d %d %d)\n", c625, c1250, raw);
		return;
	}
	int32_t mv = 625 + (int32_t)(raw - c625) * 625 / (c1250 - c625);
	console_say("vadc %lu: raw %d, %ld mV at the pin\n", chan, raw, mv);
}
#endif

/* gauge <reg>...: 16-bit registers of a MAX17050 or MAX17048 fuel gauge, in hex;
 * the PM660's readings and coulomb counter with no arguments, or
 * restart for its SoC estimate. */
static bool has_max17050(void)
{
#ifdef PMIC_VADC
	if (board->battery_driver == &battery_pmic_max17050)
		return true;
#endif
	return board->battery_driver == &battery_max17050 || board->fuel_gauge == &gauge_max17050;
}

static void cmd_gauge(const char *args)
{
	uint32_t reg;
#ifdef SOC_PM660
	if (board->battery_driver == &battery_pm660) {
		pm660_gauge_command(console_skip_spaces(args), console_say);
		return;
	}
#endif
#ifdef SOC_PMU_GAUGE
	if (!has_max17050()) {
		bcmpmu_gauge_command(args, console_say);
		return;
	}
#endif
	if (has_max17050() && !strcmp(args, "load")) {
		console_say("gauge: cell model %s\n", gauge_model_load() ? "loaded" : "not loaded");
		return;
	}
	bool msb_first = board->gauge.cell_17048 != NULL;
	if ((!has_max17050() && !msb_first) || !console_parse_num(&args, 16, &reg)) {
		console_say("usage: gauge <reg>... (hex) | load (MAX17050 only)\n");
		return;
	}
	do {
		uint8_t bytes[2];
		int ret = reg > 255 ? -1 :
				      i2c_reg_read(board->gauge.i2c.bus, board->gauge.i2c.addr,
						   (uint8_t)reg, bytes, 2);
		if (ret)
			console_say("%02lx: error %d\n", reg, ret);
		else
			console_say("%02lx: %04x\n", reg,
				    msb_first ? bytes[0] << 8 | bytes[1] :
						bytes[0] | bytes[1] << 8);
	} while (console_parse_num(&args, 16, &reg));
}

/* Reads registers of a chip no driver has, for a board being brought up:
 * the bus is set up on the pins given, which a driver may be using. */
static void cmd_i2c(const char *args)
{
	uint32_t v[6], n = 1;
	for (unsigned i = 0; i < 6; i++)
		if (!console_parse_num(&args, i >= 4 ? 16 : 10, &v[i])) {
			console_say(
				"usage: i2c <bus> <sda> <scl> <func> <addr> <reg> [bytes] (addr, reg hex)\n");
			return;
		}
	console_parse_num(&args, 10, &n);
	uint8_t bytes[16];
	if (n < 1 || n > sizeof bytes || v[4] > 0x7f || v[5] > 0xff) {
		console_say("i2c: up to %u bytes, 7-bit address, 8-bit register\n",
			    (unsigned)sizeof bytes);
		return;
	}
	int ret = i2c_init(v[0], v[1], v[2], v[3], 100000);
	if (!ret)
		ret = i2c_reg_read(v[0], (uint8_t)v[4], (uint8_t)v[5], bytes, n);
	if (ret) {
		console_say("i2c: bus %lu addr %02lx reg %02lx: error %d\n", v[0], v[4], v[5], ret);
		return;
	}
	console_say("i2c: bus %lu addr %02lx reg %02lx:", v[0], v[4], v[5]);
	for (unsigned i = 0; i < n; i++)
		console_say(" %02x", bytes[i]);
	console_say("\n");
}

#ifdef PMIC_VADC
/* The same for an SPI chip, in mode 0 at 1 MHz with a chip select line
 * of its own: the register with bit 7 set, as motion sensors take a read. */
static void cmd_spi(const char *args)
{
	uint32_t v[7], n = 1;
	for (unsigned i = 0; i < 7; i++)
		if (!console_parse_num(&args, i == 6 ? 16 : 10, &v[i])) {
			console_say(
				"usage: spi <qup> <mosi> <miso> <clk> <cs> <func> <reg> [bytes] (reg hex)\n");
			return;
		}
	console_parse_num(&args, 10, &n);
	uint8_t tx[17] = { (uint8_t)(v[6] | 0x80) }, rx[17];
	if (n < 1 || n > sizeof rx - 1 || v[6] > 0x7f) {
		console_say("spi: up to %u bytes, 7-bit register\n", (unsigned)sizeof rx - 1);
		return;
	}
	const uint8_t pins[3] = { (uint8_t)v[1], (uint8_t)v[2], (uint8_t)v[3] };
	gpio_config(v[4], 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	gpio_set(v[4], 1);
	int ret = spi_init(v[0], pins, v[5], 0, 1000000);
	if (!ret) {
		gpio_set(v[4], 0);
		ret = spi_xfer(v[0], tx, rx, n + 1);
		gpio_set(v[4], 1);
	}
	if (ret) {
		console_say("spi: qup %lu reg %02lx: error %d\n", v[0], v[6], ret);
		return;
	}
	console_say("spi: qup %lu reg %02lx:", v[0], v[6]);
	for (unsigned i = 0; i < n; i++)
		console_say(" %02x", rx[i + 1]);
	console_say("\n");
}
#endif

const struct console_command hw_commands[] = {
#ifndef SOC_SIM
	{ "mem", "<hex addr> [words | = <hex word>]", cmd_mem },
#endif
	{ "pmic", "<hex addr> [bytes | = <hex byte>]", cmd_pmic },
#ifdef PMIC_VADC
	{ "vadc", "<channel>", cmd_vadc },
#endif
	{ "gpio", "<pin> [= 0|1]", cmd_gpio },
	{ "ldo", "<n> <uV> | off", cmd_ldo },
#ifdef SOC_PMU_GAUGE
	{ "gauge", "[keep on|off | cal]", cmd_gauge },
#elif defined(SOC_PM660)
	{ "gauge", "[restart] | <reg>...", cmd_gauge },
#else
	{ "gauge", "<reg>...", cmd_gauge },
#endif
	{ "i2c", "<bus> <sda> <scl> <func> <addr> <reg> [bytes]", cmd_i2c },
#ifdef PMIC_VADC
	{ "spi", "<qup> <mosi> <miso> <clk> <cs> <func> <reg> [bytes]", cmd_spi },
#endif
	{ 0 },
};
