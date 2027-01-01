/* Telling the watches apart, with the real board tables and device
 * trees: argv are smelt's, sturgeon's, dory's, catfish's, swift's, lenok's,
 * narwhal's and sawfish's compiled trees, a tree with swift's bootloader
 * command line, ray's and firefish's trees, catfish's tree with ray's
 * panel on the command line, then beluga's tree, one naming its 41 mm
 * panel on the command line, one with lk2nd's panel node naming it, two
 * with memory banks and hoki's tree. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "bt/bt.h"
#include "display/display.h"
#include "lib/fdt.h"
#include "soc/max17050.h"
#include "check.h"
#include "brightness_policy.h"
#include "soc/stc3117.h"
#include "soc/qcom/pm660_charge.h"

const struct touch_driver touch_rmi4, touch_it7260, touch_mxt, touch_fts, touch_hx852x,
	touch_tma525, touch_raydium;
const struct hub_driver hub_stm32, hub_em7184, hub_m4, hub_nanohub, hub_lis3dsh, hub_lsm6ds3,
	hub_mpu6515, hub_icm40604, hub_xpro, hub_snshub, hub_bg;
const struct motor_driver motor_drv2605, motor_pm8226, motor_gp_pwm, motor_aw8624, motor_pm660_erm;
const struct backlight_driver backlight_lm3535, backlight_lm3530, backlight_lm36272;
const struct lux_curve lm3535_aod_curve;
const struct bt_driver bt_qca;
const struct battery_driver battery_pmic, battery_pmic_gauge, battery_max17050,
	battery_pmic_max17050, battery_smb231, battery_fan54511, battery_mp2661, battery_pm660;
const struct gauge_driver gauge_stc3117, gauge_bq27421, gauge_max17050;
const struct hands_driver hands_sop716;
const struct crown_driver crown_paj9124, crown_pat9126, crown_bg;
const struct light_driver light_tsl2584, light_nanohub, light_al3320, light_xpro, light_ltr308,
	light_snshub, light_bg;
const struct wear_driver wear_pah8011;

const struct qcom_chip chip_8026, chip_8009, chip_429;
const struct qcom_chip *chip = &chip_8026;

static uint32_t splash_w, splash_h, platform = 8, subtype;

uint32_t smem_read_hw_platform(void)
{
	return platform;
}

uint32_t smem_read_hw_subtype(void)
{
	return subtype;
}

/* smelt's fuel gauge, for the boots with no splash. */
static bool gauge_present;
static unsigned gauge_reads;

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	gauge_reads++;
	if (!gauge_present)
		return -1;
	r[0] = 0xac;
	r[1] = 0;
	return 0;
}

static unsigned splash_reads;

void display_splash_size(uint32_t *w, uint32_t *h)
{
	splash_reads++;
	*w = splash_w;
	*h = splash_h;
}

static char logged[512];

void log_printf(const char *fmt, ...)
{
	size_t n = strlen(logged);
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(logged + n, sizeof logged - n, fmt, ap);
	va_end(ap);
}

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	return 0;
}

int regulator_disable(uint32_t regulator)
{
	return 0;
}

void gpio_set(unsigned n, unsigned v)
{
}

static char reason_added[64];

void boot_reason_add(const char *s)
{
	snprintf(reason_added, sizeof reason_added, "%s", s);
}

static const struct board *detect(uint32_t w, uint32_t h, const void *fdt)
{
	splash_w = w;
	splash_h = h;
	board_assumed = false;
	board_detect(0, fdt);
	return board;
}

static void *load(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		printf("%s: not found\n", path);
		exit(1);
	}
	static char bufs[18][4096];
	static int n;
	char *b = bufs[n++];
	fread(b, 1, sizeof bufs[0], f);
	fclose(f);
	return b;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

/* Minimal flattened device tree with root compatible and /chosen bootargs. */
static const void *make_fdt(uint32_t *buf, const char *compat, const char *bootargs)
{
	static const char strings[] = "compatible\0bootargs";
	uint8_t *b = (uint8_t *)buf;
	size_t clen = strlen(compat) + 1, blen = strlen(bootargs) + 1;
	size_t cpad = (clen + 3) & ~3u, bpad = (blen + 3) & ~3u;
	size_t off = 40;
	put32(b + off, 1); /* FDT_BEGIN_NODE "" */
	put32(b + off + 4, 0);
	off += 8;
	put32(b + off, 3); /* FDT_PROP compatible */
	put32(b + off + 4, (uint32_t)clen);
	put32(b + off + 8, 0);
	memset(b + off + 12, 0, cpad);
	memcpy(b + off + 12, compat, clen);
	off += 12 + cpad;
	put32(b + off, 1); /* FDT_BEGIN_NODE "chosen" */
	memcpy(b + off + 4, "chosen\0", 8);
	off += 12;
	put32(b + off, 3); /* FDT_PROP bootargs */
	put32(b + off + 4, (uint32_t)blen);
	put32(b + off + 8, 11);
	memset(b + off + 12, 0, bpad);
	memcpy(b + off + 12, bootargs, blen);
	off += 12 + bpad;
	put32(b + off, 2);     /* FDT_END_NODE chosen */
	put32(b + off + 4, 2); /* FDT_END_NODE "" */
	put32(b + off + 8, 9); /* FDT_END */
	off += 12;
	size_t off_strings = off;
	memcpy(b + off, strings, sizeof strings);
	off += sizeof strings;
	memset(b, 0, 40);
	put32(b, 0xd00dfeed);
	put32(b + 4, (uint32_t)off);
	put32(b + 8, 40);
	put32(b + 12, (uint32_t)off_strings);
	put32(b + 32, sizeof strings);
	put32(b + 36, (uint32_t)(off_strings - 40));
	return b;
}

int main(int argc, char **argv)
{
	void *smelt = load(argv[1]), *sturgeon = load(argv[2]), *dory = load(argv[3]);
	void *catfish = load(argv[4]), *swift = load(argv[5]), *lenok = load(argv[6]);
	void *narwhal = load(argv[7]), *sawfish = load(argv[8]), *args = load(argv[9]);
	void *ray = load(argv[10]), *firefish = load(argv[11]), *ray_args = load(argv[12]);
	void *beluga = load(argv[13]), *beluga_args = load(argv[14]);
	void *beluga_panel = load(argv[15]);
	void *memory = load(argv[16]), *memory_32 = load(argv[17]);
	void *hoki = load(argv[18]);
	/* The tree names the watch. */
	CHECK(detect(400, 400, sturgeon) == &board_sturgeon);
	CHECK(detect(0, 0, sturgeon) == &board_sturgeon);
	CHECK(detect(0, 0, smelt) == &board_smelt && !board_assumed);
	CHECK(detect(360, 330, smelt) == &board_smelt);
	CHECK(detect(280, 280, dory) == &board_dory);
	CHECK(detect(0, 0, dory) == &board_dory && !board_assumed);
	CHECK(detect(320, 320, lenok) == &board_lenok);
	CHECK(detect(0, 0, lenok) == &board_lenok && !board_assumed);
	/* Without one the panel does. */
	CHECK(detect(400, 400, NULL) == &board_sturgeon && !board_assumed);
	CHECK(detect(320, 320, NULL) == &board_sparrow);
	CHECK(detect(360, 330, NULL) == &board_smelt);
	CHECK(detect(360, 325, NULL) == &board_smelt);
	CHECK(detect(280, 280, NULL) == &board_dory);
	/* dory's own SMEM platform is not smelt's. */
	platform = 131;
	CHECK(detect(280, 280, dory) == &board_dory);
	/* lenok's panel is sparrow's size, but its SMEM platform is its own. */
	platform = 132;
	CHECK(detect(320, 320, NULL) == &board_lenok && !board_assumed);
	CHECK(detect(320, 320, lenok) == &board_lenok);
	CHECK(detect(0, 0, NULL) == &board_lenok && !board_assumed);
	platform = 8;
	/* smelt's panel beats another watch's tree. */
	CHECK(detect(360, 330, sturgeon) == &board_smelt);
	/* So does its SMEM platform, whatever else comes. */
	platform = 0x41;
	CHECK(detect(0, 0, sturgeon) == &board_smelt && !board_assumed);
	CHECK(detect(0, 0, NULL) == &board_smelt && !board_assumed);
	platform = 0;
	CHECK(detect(400, 400, sturgeon) == &board_sturgeon);
	platform = 8;
	/* With no splash the gauge outranks another watch's tree, and the
	 * bus stays untouched when there is a splash. */
	gauge_present = true;
	CHECK(detect(0, 0, sturgeon) == &board_smelt && !board_assumed);
	gauge_reads = 0;
	CHECK(detect(400, 400, sturgeon) == &board_sturgeon && gauge_reads == 0);
	gauge_present = false;
	CHECK(detect(0, 0, sturgeon) == &board_sturgeon);
	/* On the APQ8009W only the tree names catfish or swift, which both
	 * read subtype 5, and the display is not looked at. Another SoC's
	 * tree names neither, and the guess drives nothing but the display
	 * and USB. */
	chip = &chip_8009;
	splash_reads = 0;
	CHECK(detect(400, 400, swift) == &board_swift && !board_assumed && splash_reads == 0);
	CHECK(detect(360, 360, narwhal) == &board_narwhal && !board_assumed && splash_reads == 0);
	CHECK(detect(390, 390, sawfish) == &board_sawfish && !board_assumed);
	CHECK(detect(400, 400, catfish) == &board_catfish && !board_assumed);
	/* sawfish shares msm-id 301 and board-id 8:5 with catfish; bootargs or
	 * their panel sizes tell them apart even when the other's tree is
	 * passed, and bootargs avoids reading the splash. */
	{
		uint32_t fdt_buf[128];
		splash_reads = 0;
		CHECK(detect(400, 400,
			     make_fdt(fdt_buf, "mobvoi,catfish", "androidboot.hardware=catfish")) ==
			      &board_catfish &&
		      !board_assumed && splash_reads == 0);
		CHECK(detect(400, 400,
			     make_fdt(fdt_buf, "mobvoi,catfish", "androidboot.hardware=sawfish")) ==
			      &board_sawfish &&
		      !board_assumed && splash_reads == 0);
		CHECK(detect(400, 400,
			     make_fdt(fdt_buf, "mobvoi,catfish",
				      "androidboot.hardware=sawshark")) == &board_sawfish &&
		      !board_assumed && splash_reads == 0);
	}
	CHECK(detect(390, 390, catfish) == &board_sawfish && !board_assumed);
	CHECK(detect(400, 400, sawfish) == &board_catfish && !board_assumed);
	CHECK(detect(390, 390, NULL) == &board_sawfish && !board_assumed);
	CHECK(detect(0, 0, catfish) == &board_catfish && !board_assumed);
	CHECK(detect(454, 454, catfish) == &board_firefish && !board_assumed);
	CHECK(detect(0, 0, ray) == &board_ray && detect(0, 0, firefish) == &board_firefish);
	CHECK(detect(454, 454, ray) == &board_firefish &&
	      detect(400, 400, firefish) == &board_catfish);
	CHECK(detect(390, 390, ray_args) == &board_ray && !strcmp(board_detected_by, "bootargs"));
	CHECK(detect(454, 454, ray_args) == &board_ray && !strcmp(board_detected_by, "bootargs"));
	{
		uint32_t fdt_buf[128];
		CHECK(detect(390, 390,
			     make_fdt(fdt_buf, "mobvoi,catfish", "androidboot.hardware=ray")) ==
			      &board_ray &&
		      !board_assumed);
		CHECK(detect(0, 0,
			     make_fdt(fdt_buf, "qcom,apq8009w", "androidboot.hardware=firefish")) ==
			      &board_firefish &&
		      !strcmp(board_detected_by, "bootargs"));
		CHECK(!boot_get_arg("androidboot.ots="));
		detect(0, 0,
		       make_fdt(fdt_buf, "mobvoi,catfish",
				"androidboot.hardware=ray androidboot.ots=1x74"));
		memset(fdt_buf, 0, sizeof fdt_buf);
		CHECK(boot_get_arg("androidboot.ots=") &&
		      !strcmp(boot_get_arg("androidboot.ots="), "1x74"));
		CHECK(!boot_get_arg("androidboot.hardware="));
	}
	CHECK(detect(390, 390, swift) == &board_swift &&
	      detect(454, 454, narwhal) == &board_narwhal);
	CHECK(detect(454, 454, NULL) == &board_firefish && !board_assumed);
	/* beluga's two sizes share a tree: the panel the bootloader lit
	 * tells them apart, or else the one lk2nd's panel node or the
	 * command line names. A splash of neither size says nothing. */
	CHECK(detect(402, 476, beluga) == &board_beluga && !board_assumed);
	CHECK(detect(320, 360, beluga) == &board_beluga_41 && !board_assumed);
	/* Unconfirmed, the 41 mm cell's limits: the 46 mm display, but
	 * never the 46 mm cell's 875 mA into a 300 mAh cell. */
	const struct board *unsure = detect(0, 0, beluga);
	CHECK(unsure != &board_beluga && unsure != &board_beluga_41 && !board_assumed);
	CHECK(unsure->panel.width == 402 && unsure->panel.height == 476 &&
	      unsure->touch == &touch_tma525 && unsure->battery_driver == &battery_pm660);
	CHECK(unsure->gauge.pm660_cell == board_beluga_41.gauge.pm660_cell &&
	      unsure->gauge.pm660_cell->fcc_max_ma <= 425 &&
	      unsure->gauge.pm660_cell->therm_coeffs[0] == 0x9d);
	CHECK(detect(400, 400, beluga) == unsure);
	/* The name is advertised next to the flags and the 128-bit service
	 * UUID, which leave 8 of the 31 bytes. */
	const struct board *const named[] = { &board_sturgeon,  &board_sparrow,  &board_smelt,
					      &board_dory,      &board_lenok,    &board_catfish,
					      &board_swift,     &board_narwhal,  &board_sawfish,
					      &board_ray,       &board_firefish, &board_beluga,
					      &board_beluga_41, &board_hoki,     unsure };
	for (unsigned i = 0; i < sizeof named / sizeof named[0]; i++)
		CHECK(strlen(named[i]->name) <= 8);
	CHECK(detect(0, 0, beluga_args) == &board_beluga_41 && !board_assumed);
	CHECK(detect(402, 476, beluga_args) == &board_beluga);
	CHECK(detect(0, 0, beluga_panel) == &board_beluga_41 && !board_assumed);
	CHECK(detect(400, 400, beluga_panel) == &board_beluga_41);
	CHECK(detect(400, 400, beluga_args) == &board_beluga_41);
	CHECK(detect(402, 476, beluga_panel) == &board_beluga);
	subtype = 5;
	CHECK(detect(400, 400, swift) == &board_swift && !board_assumed);
	CHECK(detect(0, 0, catfish) == &board_catfish && !board_assumed);
	const struct board *bare = detect(400, 400, NULL);
	CHECK(bare != &board_catfish && bare != &board_swift && bare != &board_narwhal &&
	      bare != &board_sawfish && bare != &board_ray && bare != &board_firefish &&
	      board_assumed);
	CHECK(detect(400, 400, sturgeon) == bare && board_assumed);
	CHECK(bare->panel.width == 400 &&
	      bare->panel.reset_gpio == board_catfish.panel.reset_gpio &&
	      bare->usb_phy_init[0] == board_catfish.usb_phy_init[0]);
	CHECK(!bare->touch && !bare->touch_alt && !bare->hub && !bare->light && !bare->motor &&
	      !bare->battery_driver && !bare->bt.patch && !bare->keys[0].gpio && !bare->fuel_gauge);
	subtype = 0;
	CHECK(detect(0, 0, NULL) == bare && board_assumed);
	chip = &chip_8026;
	/* An SDA429W that no tree names gets nobody's pins, buses or charger. */
	chip = &chip_429;
	splash_reads = gauge_reads = 0;
	const struct board *bare_429 = detect(400, 400, sturgeon);
	CHECK(board_assumed && splash_reads == 0 && gauge_reads == 0);
	CHECK(detect(400, 400, swift) == bare_429 && detect(0, 0, NULL) == bare_429);
	CHECK(!strcmp(bare_429->name, "sda429w") && bare_429->hole_end == HOLE_429_END &&
	      !bare_429->panel.lines && !bare_429->touch && !bare_429->hub &&
	      !bare_429->battery_driver && !bare_429->fuel_gauge && !bare_429->bt.patch &&
	      !bare_429->bt.wcnss);
	CHECK(detect(416, 416, NULL) == bare_429 && board_assumed);
	splash_reads = 0;
	CHECK(detect(0, 0, hoki) == &board_hoki && !board_assumed && splash_reads == 0 &&
	      !strcmp(board_detected_by, "device tree"));
	{
		uint32_t fdt_buf[128];
		CHECK(detect(416, 416, make_fdt(fdt_buf, "qcom,sdm429w", "")) == bare_429);
	}
	chip = &chip_8009;
	CHECK(detect(416, 416, hoki) != &board_hoki && board_assumed);
	chip = &chip_8026;
	/* An APQ8026 is never taken for either. */
	CHECK(detect(400, 400, swift) == &board_sturgeon && !board_assumed);
	/* A guess stays a guess. */
	CHECK(detect(0, 0, NULL) == &board_sturgeon && board_assumed);
	CHECK(detect(400, 0, NULL) == &board_sturgeon && board_assumed);
	CHECK(detect(123, 456, NULL) == &board_sturgeon && board_assumed);

	/* The bootloader's command line is logged, the panel without its
	 * driver prefix; swift's AsteroidOS image carries an older one that
	 * its bootloader appends to. Our trees' own chosen node is empty. */
	chip = &chip_8009;
	logged[0] = 0;
	CHECK(detect(400, 400, args) == &board_swift);
	CHECK(strstr(
		logged,
		"bootargs: bootloader=swift1003307/swift-7.2.331.9 reason=reboot "
		"rebootmode=0x77665501/0x77665500 hw=SWIFT_PR panel=h139bln01_400_cmd:1:none\n"));
	CHECK(boot_get_args() && !strcmp(reason_added, ", bootloader says reboot"));
	logged[0] = 0;
	reason_added[0] = 0;
	detect(400, 400, swift);
	CHECK(!strstr(logged, "bootargs:") && !boot_get_args() && !reason_added[0]);
	chip = &chip_8026;
	{
		char v[16];
		static const char line[] = "xa=1 a=2 b= a=2 a= a=33333333333333333333";
		CHECK(fdt_get_bootarg(line, sizeof line, "a=", v, sizeof v) == 15 &&
		      !strcmp(v, "2/3333333333333"));
		CHECK(fdt_get_bootarg(line, sizeof line, "b=", v, sizeof v) == 0 && !v[0]);
		CHECK(fdt_get_bootarg(line, sizeof line, "c=", v, sizeof v) == 0 && !v[0]);
		CHECK(fdt_get_bootarg(line, 3, "xa=", v, sizeof v) == 0);
		static const char list[] = { 'a', 0, 'b', 'c', 0, 'd', 'e' };
		CHECK(fdt_strlist_has(list, sizeof list, "a") &&
		      fdt_strlist_has(list, sizeof list, "bc"));
		CHECK(!fdt_strlist_has(list, sizeof list, "de") &&
		      !fdt_strlist_has(list, sizeof list, "b"));
	}

	/* The banks the bootloader put in /memory add up; the placeholder's
	 * zero sizes and a missing tree give nothing. */
	CHECK(fdt_get_memory_size(memory) == 0x40000000);
	CHECK(fdt_get_memory_size(memory_32) == 0x20000000);
	CHECK(fdt_get_memory_size(swift) == 0 && fdt_get_memory_size(NULL) == 0);

	/* The PMIC charger stays off on smelt. */
	CHECK(board_smelt.battery_driver == &battery_max17050);
	CHECK(!board_smelt.battery);
	CHECK(!board_smelt.chg.vdd_max_mv && !board_smelt.chg.ibat_max_ma);
	CHECK(board_sturgeon.battery_driver == &battery_pmic);
	CHECK(board_sparrow.battery_driver == &battery_pmic);
	/* dory charges with the PMIC and measures with its gauge, and the
	 * charger's limits are its cell's. */
	CHECK(board_dory.battery_driver == &battery_pmic_max17050 && !board_dory.battery);
	/* lenok charges with the PMIC and measures with its bq27421, and its
	 * touch controller's I/O supply is its own LDO. */
	CHECK(board_lenok.battery_driver == &battery_pmic_gauge &&
	      board_lenok.fuel_gauge == &gauge_bq27421);
	CHECK(board_lenok.chg.vdd_max_mv == 4350 && board_lenok.chg.step_down_mv == 4215 &&
	      board_lenok.chg.no_thermistor);
	for (unsigned i = 1; i < board_lenok.therm_n; i++)
		CHECK(board_lenok.therm[i].decidegrees > board_lenok.therm[i - 1].decidegrees &&
		      board_lenok.therm[i].voltage_mv < board_lenok.therm[i - 1].voltage_mv);
	CHECK(board_lenok.touch_pins.ldo_io == 22 && board_lenok.touch_pins.ldo == 15);
	/* Its motion chip has no hub: it is on the bus the ADSP had, with
	 * its interrupt a wake pin. */
	CHECK(board_lenok.hub == &hub_mpu6515 && board_lenok.hub_pins.i2c.bus == 2 &&
	      board_lenok.hub_pins.mpm == 14);
	/* Its motor takes GP0, where dory's takes GP1, and switches its own supply. */
	CHECK(board_lenok.motor == &motor_gp_pwm && board_lenok.motor_pins.pwm_gp0 &&
	      board_lenok.motor_pins.ldo == 28);
	CHECK(board_dory.motor == &motor_gp_pwm && !board_dory.motor_pins.pwm_gp0 &&
	      !board_dory.motor_pins.ldo);
	CHECK(board_lenok.gpios_low[0] == 46 && board_lenok.gpios_low[1] == 72 &&
	      !board_dory.gpios_low[0]);
	CHECK(board_dory.chg.vdd_max_mv == 4350 && board_dory.chg.ibat_max_ma == 400 &&
	      board_dory.chg.no_thermistor);
	CHECK(board_dory.gauge.model && board_dory.gauge.model->design_cap == 0x0320 &&
	      !board_dory.gauge.dock);
	for (unsigned i = 1; i < board_dory.therm_n; i++)
		CHECK(board_dory.therm[i].decidegrees > board_dory.therm[i - 1].decidegrees &&
		      board_dory.therm[i].voltage_mv < board_dory.therm[i - 1].voltage_mv);

	/* catfish's SMB231 setup ends in a full write of CFG8, and its cell
	 * numbers come from the hub. */
	const struct board_reg *r = board_catfish.charger.setup;
	unsigned n = board_catfish.charger.setup_n;
	CHECK(n == 8 && r[n - 1].reg == 0x08 && !r[n - 1].mask && r[n - 1].value == 0xd9);
	CHECK(board_catfish.charger.cell_mah == 415 && board_catfish.charger.irqs_awake == 0xbf &&
	      board_catfish.charger.irqs_asleep == 0x21 && board_catfish.charger.cmd1 == 2 &&
	      !board_catfish.fuel_gauge);

	/* swift: its own touch controller, none of catfish's hub or
	 * Bluetooth, and the vendor's power key reset. */
	CHECK(board_swift.touch == &touch_hx852x && !board_swift.touch_alt &&
	      board_swift.touch_pins.mpm == 10);
	CHECK(board_swift.light == &light_al3320 && board_swift.light_pins.i2c.bus == 1);
	/* Its LSM6DS3 is on SPI, apart from the touch and charger buses. */
	CHECK(board_swift.hub == &hub_lsm6ds3 && board_swift.hub_pins.spi == 3 &&
	      board_swift.hub_pins.cs == 2 && board_swift.hub_pins.mpm == 36);
	/* Its charger is set up as stock leaves it, with the cell's numbers
	 * from its STC3117. */
	CHECK(board_swift.battery_driver == &battery_smb231 &&
	      board_swift.fuel_gauge == &gauge_stc3117 && board_swift.gauge.cell &&
	      board_swift.gauge.i2c.bus == board_swift.charger.i2c.bus);
	/* narwhal's motion sensor sits where swift's does. */
	CHECK(board_narwhal.hub == &hub_icm40604 &&
	      board_narwhal.hub_pins.spi == board_swift.hub_pins.spi &&
	      board_narwhal.hub_pins.irq == board_swift.hub_pins.irq &&
	      board_narwhal.hub_pins.mpm == 36);
	/* narwhal's Bluetooth is catfish's UART with its own patch, and its
	 * address comes from the bootloader. */
	CHECK(board_narwhal.bt.uart == board_catfish.bt.uart &&
	      board_narwhal.bt.gpio == board_catfish.bt.gpio && board_narwhal.bt.addr_chosen &&
	      !board_narwhal.bt.addr_part && board_narwhal.bt.patch);
	/* narwhal's FAN54511 shares its bus with the MAX17050, which takes the
	 * temperature from the host and its cell model from the board. */
	CHECK(board_narwhal.battery_driver == &battery_fan54511 &&
	      board_narwhal.fuel_gauge == &gauge_max17050 && board_narwhal.gauge.model &&
	      board_narwhal.gauge.host_temp && board_narwhal.therm_n &&
	      board_narwhal.gauge.i2c.bus == board_narwhal.charger.i2c.bus &&
	      board_narwhal.charger.mpm == 33);
	/* sawfish: TMA525 touch on QUP3, MP2661 and MAX17055 on QUP5 with
	 * MPP2 thermistor, XPRO sensor hub on QUP4 SPI, and BCM43430A1 on
	 * UART2. */
	CHECK(board_sawfish.touch == &touch_tma525 && board_sawfish.touch_pins.i2c.bus == 3 &&
	      board_sawfish.touch_pins.mpm == 34 && board_sawfish.touch_pins.x_first);
	CHECK(board_sawfish.battery_driver == &battery_mp2661 &&
	      board_sawfish.fuel_gauge == &gauge_max17050 && board_sawfish.gauge.model_17055 &&
	      board_sawfish.gauge.host_temp && board_sawfish.therm_n &&
	      board_sawfish.therm_adc.chan == 0x11 && board_sawfish.therm_adc.mpp == 2 &&
	      board_sawfish.gauge.i2c.bus == board_sawfish.charger.i2c.bus &&
	      board_sawfish.charger.mpm == 8);
	for (unsigned i = 1; i < board_sawfish.therm_n; i++)
		CHECK(board_sawfish.therm[i].decidegrees > board_sawfish.therm[i - 1].decidegrees &&
		      board_sawfish.therm[i].voltage_mv < board_sawfish.therm[i - 1].voltage_mv);
	CHECK(board_sawfish.hub == &hub_xpro && board_sawfish.light == &light_xpro &&
	      board_sawfish.hub_pins.spi == 4 && board_sawfish.hub_pins.mpm == 9 &&
	      board_sawfish.hub_pins.gesture_mpm == 19);
	CHECK(board_sawfish.bt.uart == 2 && board_sawfish.bt.ldo == 9 &&
	      board_sawfish.bt.mpm == 50 && board_sawfish.bt.patch &&
	      !strcmp(board_sawfish.bt.addr_part, "nvdata"));
	static const uint8_t live[] = { 0xc4, 0x30, 0x01, 0x17, 0x12, 0x0d, 0x23, 0x08, 0x61 };
	uint8_t chip[9];
	memcpy(chip, live, sizeof chip);
	for (unsigned i = 0; i < board_swift.charger.setup_n; i++) {
		const struct board_reg *s = &board_swift.charger.setup[i];
		uint8_t v = s->mask ? (uint8_t)((chip[s->reg] & ~s->mask) | s->value) : s->value;
		CHECK(v == live[s->reg]);
	}
	CHECK(board_swift.charger.irqs_awake == 0xbb && board_swift.charger.cmd1 == 1 &&
	      board_swift.charger.cell_mah == 340 && board_swift.charger.hold_low == 17 &&
	      board_swift.charger.pmic_charger_off && !board_catfish.charger.pmic_charger_off);
	CHECK(!board_swift.charger.cable_from_pmic && !board_catfish.charger.cable_from_pmic);
	/* Only swift has the WCNSS in the UI heap, so only its heap starts
	 * after it; beluga's is in its own hole, in its stock carve-out. */
	CHECK(board_swift.bt.wcnss && !board_catfish.bt.wcnss && !board_smelt.bt.wcnss &&
	      !board_dory.bt.wcnss && !board_swift.bt.wcnss_base);
	for (unsigned i = 0; i < 2; i++) {
		const struct board *b = i ? &board_beluga_41 : &board_beluga;
		CHECK(b->bt.wcnss &&
		      b->bt.wcnss_base - HOLE_8009_END < b->hole_end - HOLE_8009_END &&
		      b->bt.wcnss_end <= b->hole_end && b->bt.wcnss_base < b->bt.wcnss_end);
		CHECK(b->bt.wcnss_base + PHYS_OFFSET_8009 == 0x8d200000 &&
		      b->bt.wcnss_end - b->bt.wcnss_base == 0x600000);
		CHECK(!strcmp(b->bt.wcnss_fw_part, "modem") &&
		      !strcmp(b->bt.wcnss_fw_path, "/image/wcnss") &&
		      !strcmp(b->bt.wcnss_nv_part, "persist"));
	}
	CHECK(!board_swift.bt.patch && board_swift.key_reset_ms == 6720 &&
	      board_swift.motor == &motor_pm8226);
	CHECK(!board_catfish.key_reset_ms);
	/* Only a watch that does not start this firmware by itself stops in
	 * fastboot after a crash. */
	CHECK(board_swift.crash_to_fastboot && !board_beluga.crash_to_fastboot &&
	      !board_beluga_41.crash_to_fastboot && !board_catfish.crash_to_fastboot &&
	      !board_dory.crash_to_fastboot && !board_smelt.crash_to_fastboot &&
	      !board_sturgeon.crash_to_fastboot && !board_sparrow.crash_to_fastboot);
	/* beluga's Apollo3, on BLSP1 QUP4 as the vendor's snshub. */
	for (unsigned i = 0; i < 2; i++) {
		const struct board *b = i ? &board_beluga_41 : &board_beluga;
		CHECK(b->hub == &hub_snshub && b->light == &light_snshub && b->heart_rate);
		CHECK(b->hub_pins.spi == 4 && b->hub_pins.gpio == 12 && b->hub_pins.func == 1 &&
		      b->hub_pins.cs == 14 && b->hub_pins.reset == 97);
		CHECK(b->hub_pins.dn_int == 99 && b->hub_pins.dn_ack == 92 &&
		      b->hub_pins.up_int == 28 && b->hub_pins.up_ack == 91);
	}
	/* swift's AsteroidOS ramoops is in RAM that the firmware maps and
	 * leaves alone: between the UI heap and GPU memory. */
	CHECK(board_swift.aos_ramoops.phys == 0x8fe00000 &&
	      board_swift.aos_ramoops.size == 0x200000 &&
	      board_swift.aos_ramoops.phys - PHYS_OFFSET_8009 >= UI_HEAP_BASE + UI_HEAP_SIZE &&
	      board_swift.aos_ramoops.phys - PHYS_OFFSET_8009 + board_swift.aos_ramoops.size <=
		      GPU_MEM_BASE);
	CHECK(!board_catfish.aos_ramoops.size && !board_dory.aos_ramoops.size &&
	      !board_smelt.aos_ramoops.size);
	/* beluga's copy is where its bootloader reads a log, in the APQ8026's
	 * layout, and in RAM the firmware maps and leaves alone: between the
	 * section of its own log and that of Linux's. */
	const struct ramoops_layout *bl = &board_beluga.aos_ramoops;
	CHECK(bl->phys == 0x9fa80000 && bl->size == RAMOOPS_SIZE &&
	      bl->record_size == RAMOOPS_RECORD_MAX && bl->console_size == RAMOOPS_CONSOLE_SIZE &&
	      bl->phys - PHYS_OFFSET_8009 >= (RAMOOPS_BASE & ~0xfffffu) + 0x100000 &&
	      bl->phys + bl->size <= RAMOOPS_8009_PHYS &&
	      !memcmp(bl, &board_beluga_41.aos_ramoops, sizeof *bl));
	/* beluga's modem and peripheral carve-outs cover the usual UI heap:
	 * only it leaves them unmapped and has its heap higher up. */
	CHECK(board_beluga.hole_end == HOLE_BELUGA_END &&
	      board_beluga_41.hole_end == HOLE_BELUGA_END && !board_catfish.hole_end &&
	      !board_swift.hole_end && !board_narwhal.hole_end && !board_sturgeon.hole_end);
	/* beluga's PM660 has none of the PM8916's parts set up yet: only the
	 * upper button beside its power key, and the panel's enable lines.
	 * Touch is the TMA525 on QUP3, which wakes the watch through the MPM,
	 * with the Apollo3's grid on the 46 mm watch. */
	const struct board *ba[] = { &board_beluga, &board_beluga_41 };
	for (unsigned i = 0; i < 2; i++)
		CHECK(ba[i]->touch == &touch_tma525 && ba[i]->touch_pins.i2c.bus == 3 &&
		      ba[i]->touch_pins.i2c.sda == 29 && ba[i]->touch_pins.i2c.scl == 30 &&
		      ba[i]->touch_pins.i2c.func == 1 && ba[i]->touch_pins.i2c.addr == 0x24 &&
		      ba[i]->touch_pins.irq == 98 && ba[i]->touch_pins.mpm == 38 &&
		      ba[i]->touch_pins.reset == 31 && ba[i]->touch_pins.power_gpio == 94 &&
		      ba[i]->touch_pins.ldo_io == 11 && ba[i]->touch_pins.ldo_io_uv == 1800000);
	/* The AW8624 on QUP1, its reset released by gpio 18. */
	for (unsigned i = 0; i < 2; i++)
		CHECK(ba[i]->motor == &motor_aw8624 && ba[i]->motor_pins.i2c.bus == 1 &&
		      ba[i]->motor_pins.i2c.sda == 6 && ba[i]->motor_pins.i2c.scl == 7 &&
		      ba[i]->motor_pins.i2c.func == 3 && ba[i]->motor_pins.i2c.addr == 0x5a &&
		      ba[i]->motor_pins.enable == 18);
	CHECK(board_beluga.touch_pins.grid_w == 368 && board_beluga.touch_pins.grid_h == 448 &&
	      !board_beluga_41.touch_pins.grid_w && !board_beluga_41.touch_pins.grid_h);
	/* Each size charges its own cell, never past the vendor's limits. */
	const struct pm660_cell *c46 = board_beluga.gauge.pm660_cell,
				*c41 = board_beluga_41.gauge.pm660_cell;
	CHECK(board_beluga.battery_driver == &battery_pm660 &&
	      board_beluga_41.battery_driver == &battery_pm660);
	CHECK(c46 && c46->mah == 435 && c46->fcc_max_ma == 875 && c46->icl_ma == 1500 &&
	      c46->zone_ma[4] == 875 && c46->therm_coeffs[0] == 0xa1);
	CHECK(c41 && c41->mah == 300 && c41->fcc_max_ma == 425 && c41->icl_ma == 1500 &&
	      c41->zone_ma[4] == 400 && c41->therm_coeffs[0] == 0x9d);
	for (unsigned i = 0; c46 && c41 && i < PM660_ZONES; i++)
		CHECK(c46->zone_ma[i] <= c46->fcc_max_ma && c41->zone_ma[i] <= c41->fcc_max_ma);
	/* Each tree's own gauge profile: NOM_CAP, word 58, is 443 and 307 mAh. */
	CHECK(c46 && c46->profile && c46->profile[136] == 0xbb && c46->profile[137] == 0x01 &&
	      c46->cutoff_mv == 3420 && c46->sys_term_ma == -40);
	CHECK(c41 && c41->profile && c41->profile[136] == 0x33 && c41->profile[137] == 0x01 &&
	      c41->cutoff_mv == 3500 && c41->sys_term_ma == -30);
	CHECK(!board_beluga.bt.patch && !board_beluga.resin_key);
	CHECK(board_beluga.keys[0].gpio == 90 && board_beluga.keys[0].mpm == 30 &&
	      !board_beluga.keys[1].gpio && board_beluga.pmic_mpm == 62);
	CHECK(board_beluga.panel.enable_gpio[0] == 93 && board_beluga.panel.enable_gpio[1] == 95 &&
	      board_beluga.panel.enable_gpio[2] == 110 &&
	      !memcmp(board_beluga.panel.enable_gpio, board_beluga_41.panel.enable_gpio,
		      sizeof board_beluga.panel.enable_gpio) &&
	      !board_catfish.panel.enable_gpio[0] && !board_swift.panel.enable_gpio[0] &&
	      !board_narwhal.panel.enable_gpio[0]);
	CHECK(board_beluga.panel.width == 402 && board_beluga.panel.height == 476 &&
	      board_beluga_41.panel.width == 320 && board_beluga_41.panel.height == 360 &&
	      !board_beluga.panel.on_n && !board_beluga_41.panel.on_n);
	CHECK(board_swift.panel.lp_commands && !board_catfish.panel.lp_commands &&
	      !board_dory.panel.lp_commands && !board_smelt.panel.lp_commands &&
	      !board_sturgeon.panel.lp_commands && !board_sparrow.panel.lp_commands);
	CHECK(board_swift.panel.brightness_levels &&
	      board_swift.panel.brightness_levels[6][0] == 8 &&
	      board_swift.panel.brightness_levels[20][20] == 100 &&
	      !board_catfish.panel.brightness_levels && !board_dory.panel.brightness_levels &&
	      !board_smelt.panel.brightness_levels && !board_sturgeon.panel.brightness_levels &&
	      !board_sparrow.panel.brightness_levels);
	/* Only swift's RESIN is a key, and catfish keeps its one gpio key. */
	CHECK(board_swift.resin_key && board_swift.keys[0].gpio == 90 &&
	      board_swift.keys[1].gpio == 91);
	CHECK(!board_catfish.resin_key && board_catfish.keys[0].gpio == 98 &&
	      !board_catfish.keys[1].gpio);
	CHECK(!board_sturgeon.resin_key && !board_dory.resin_key && !board_smelt.resin_key &&
	      !board_sparrow.resin_key);

	static const struct board *const fossil[] = { &board_ray, &board_firefish };
	for (unsigned i = 0; i < 2; i++) {
		const struct board *b = fossil[i];
		CHECK(b->hub == &hub_lsm6ds3 && b->hub_pins.spi == 6 && b->hub_pins.gpio == 8 &&
		      b->hub_pins.cs == 10 && b->hub_pins.axes[0] == -2 &&
		      b->hub_pins.axes[1] == -1 && b->hub_pins.axes[2] == -3);
		CHECK(b->touch == &touch_raydium && b->touch_pins.range == b->panel.width &&
		      b->crown == &crown_pat9126 &&
		      b->crown_pins.i2c.bus == b->touch_pins.i2c.bus && !b->crown_pins.mpm &&
		      b->light == &light_ltr308);
		CHECK(!b->panel.on_n && b->panel.io_ldo == 6 && b->panel.io_uv == 1800000 &&
		      b->light_pins.cal_off == 0x100 && b->light_pins.cal_default == 100);
		CHECK(b->heart_rate && b->hr_pins.addr == 0x15 && b->hr_pins.irq == 110 &&
		      b->light_pins.i2c.bus == 1);
		CHECK(b->wear == &wear_pah8011 && b->hr_pins.touch == 95 &&
		      b->hr_pins.touch_mpm == 35);
		CHECK(b->battery_driver == &battery_smb231 && b->fuel_gauge == &gauge_stc3117 &&
		      b->gauge.cell && b->gauge.cell->cnom_mah == b->charger.cell_mah &&
		      !b->charger.suspend && b->charger.pmic_charger_off);
		CHECK(b->charger.cable_from_pmic);
		r = b->charger.setup;
		n = b->charger.setup_n;
		CHECK(n == 9 && r[3].value == (0 << 5 | 22) && !r[n - 1].mask &&
		      r[n - 1].value == 0x80);
		CHECK(b->bt.wcnss && !strcmp(b->bt.wcnss_fw_part, "modem") &&
		      !strcmp(b->bt.addr_part, "persist") && b->key_reset_ms == 10256 &&
		      !b->aos_ramoops.size && b->panel.refresh_hz == 45 && b->panel.wake_n);
	}
	CHECK(board_ray.panel.width == 390 && board_ray.charger.cell_mah == 300 &&
	      board_ray.panel.wake[5].data[1] == 2);
	CHECK(board_firefish.panel.width == 454 && board_firefish.charger.cell_mah == 330 &&
	      board_firefish.panel.wake[5].data[1] == 10);
	CHECK(!board_swift.hub_pins.axes[0] && !board_narwhal.hub_pins.axes[0]);

	/* hoki's UI heap is above its carve-outs, and its panel fits the frame
	 * buffer below them. */
	CHECK(board_hoki.hole_end == 0x0a300000 && board_hoki.hole_end > UI_HEAP_BASE);
	CHECK(board_hoki.panel.width == 416 && board_hoki.panel.height == 416 &&
	      board_hoki.panel.round && board_hoki.panel.lines == 420 &&
	      board_hoki.panel.refresh_hz == 45 && 2 * 416 * 416 * 4 <= FB_429_SIZE);
	CHECK(board_hoki.panel.te_gpio == 24 && board_hoki.panel.reset_gpio == 60 &&
	      board_hoki.panel.enable_gpio[0] == 69 && !board_hoki.panel.enable_gpio[1] &&
	      board_hoki.panel.io_ldo == 11 && board_hoki.panel.io_uv == 1800000 &&
	      board_hoki.panel.lp_commands && !board_hoki.panel.on_n);
	/* A brightness in the wake commands would undo the level set before. */
	for (unsigned i = 0; i < board_hoki.panel.wake_n; i++)
		CHECK(board_hoki.panel.wake[i].cmd != 0x51);
	CHECK(board_hoki.panel.idle_on_n == 2 && board_hoki.panel.idle_on[1].cmd == 0x39 &&
	      board_hoki.panel.idle_off_n == 2 && board_hoki.panel.idle_off[1].cmd == 0x38);
	CHECK(board_hoki.touch == &touch_raydium && board_hoki.touch_pins.i2c.bus == 4 &&
	      board_hoki.touch_pins.i2c.sda == 14 && board_hoki.touch_pins.i2c.scl == 15 &&
	      board_hoki.touch_pins.i2c.func == 3 && board_hoki.touch_pins.i2c.addr == 0x39 &&
	      board_hoki.touch_pins.irq == 65 && board_hoki.touch_pins.reset == 64 &&
	      board_hoki.touch_pins.mpm == 27 && board_hoki.touch_pins.range == 416);
	/* Nothing names L13, which the DSI PHY and the eMMC need too. */
	CHECK(!board_hoki.touch_pins.ldo && !board_hoki.touch_pins.ldo_io &&
	      !board_hoki.usb_rails_off && !board_hoki.unused_ldos[0]);
	CHECK(board_hoki.keys[0].gpio == 35 && board_hoki.keys[0].mpm == 11 &&
	      !board_hoki.keys[1].gpio && board_hoki.resin_key && board_hoki.pmic_mpm == 62);
	CHECK(!memcmp(board_hoki.usb_phy_init, (const uint8_t[4]){ 0x73, 0x3f, 0x7f }, 4));
	CHECK(board_hoki.motor == &motor_pm660_erm && board_hoki.motor_pins.vib_mv == 3200);
	CHECK(board_hoki.hub == &hub_bg && board_hoki.light == &light_bg &&
	      board_hoki.crown == &crown_bg && board_hoki.hub_pins.irq == 43 &&
	      board_hoki.hub_pins.mpm == 22 && !board_hoki.heart_rate);
	CHECK(board_hoki.bt.driver == &bt_qca && !board_hoki.bt.wcnss && board_hoki.bt.uart == 6 &&
	      board_hoki.bt.gpio == 20 && board_hoki.bt.func == 2 && board_hoki.bt.reg_on == 47 &&
	      board_hoki.bt.core_on == 57 && board_hoki.bt.mpm == 13);
	CHECK(board_hoki.bt.smps == 5 && board_hoki.bt.smps_uv == 1352000 && !board_hoki.bt.ldo);
	CHECK(!strcmp(board_hoki.bt.fw_part, "bluetooth") &&
	      !strcmp(board_hoki.bt.patch, "image/apbtfw11.tlv") &&
	      !strcmp(board_hoki.bt.nvm, "image/apnv11.bin") &&
	      !strcmp(board_hoki.bt.addr_part, "persist") &&
	      !strcmp(board_hoki.bt.addr_path, "btmac.ini"));
	CHECK(!board_sturgeon.bt.driver && !board_beluga.bt.driver);
	/* NOM_CAP is 299 mAh, and the gauge's last used word is there. */
	const struct pm660_cell *hoki_cell = board_hoki.gauge.pm660_cell;
	CHECK(board_hoki.battery_driver == &battery_pm660 && hoki_cell &&
	      hoki_cell->icl_ma == 800 && hoki_cell->policy);
	CHECK(hoki_cell && hoki_cell->mah == 300 && hoki_cell->fcc_max_ma == 300 &&
	      hoki_cell->float_mv == 4450 && hoki_cell->chg_term_ma == 25 &&
	      hoki_cell->cutoff_mv == 3200 && hoki_cell->empty_mv == 2850 &&
	      hoki_cell->sys_term_ma == -125 && hoki_cell->therm_coeffs[0] == 0xd2);
	CHECK(hoki_cell && hoki_cell->profile && hoki_cell->profile[0] == 0xa2 &&
	      hoki_cell->profile[136] == 0x2b && hoki_cell->profile[137] == 0x01 &&
	      hoki_cell->profile[148] == 0xff && !hoki_cell->profile[PM660_PROFILE_LEN - 1]);

	/* Only smelt's always-on face has its own backlight code. */
	CHECK(board_smelt.backlight_aod_code == 36 && board_smelt.aod_curve == &lm3535_aod_curve);
	CHECK(!board_sturgeon.backlight_aod_code && !board_sparrow.backlight_aod_code);

	/* Only smelt has a light sensor, and nothing turns its rail off. */
	CHECK(board_smelt.light == &light_tsl2584 && board_smelt.light_pins.i2c.addr == 0x29);
	CHECK(!board_sturgeon.light && !board_sparrow.light);
	for (unsigned i = 0; i < sizeof board_smelt.unused_ldos; i++)
		CHECK(board_smelt.unused_ldos[i] != board_smelt.light_pins.ldo);

	/* Malformed device trees must not read out of bounds. */
	{
		uint8_t buf[128];
		uint32_t len = 0;
		static const uint32_t hdr[10] = { 0xd00dfeed, 0, 40, 0, 40, 17, 16, 0, 0, 0 };
#define PUT32(b, o, v)                               \
	do {                                         \
		(b)[o] = (uint8_t)((v) >> 24);       \
		(b)[(o) + 1] = (uint8_t)((v) >> 16); \
		(b)[(o) + 2] = (uint8_t)((v) >> 8);  \
		(b)[(o) + 3] = (uint8_t)(v);         \
	} while (0)
#define INIT_FDT(ssize, strsize)                         \
	do {                                             \
		memset(buf, 0, sizeof buf);              \
		for (unsigned k = 0; k < 10; k++)        \
			PUT32(buf, k * 4, hdr[k]);       \
		PUT32(buf, 4, 40 + (ssize) + (strsize)); \
		PUT32(buf, 12, 40 + (ssize));            \
		PUT32(buf, 32, (strsize));               \
		PUT32(buf, 36, (ssize));                 \
	} while (0)

		/* Extra FDT_END_NODE followed by FDT_BEGIN_NODE. */
		INIT_FDT(20, 4);
		PUT32(buf, 40, 2); /* FDT_END_NODE */
		PUT32(buf, 44, 1); /* FDT_BEGIN_NODE */
		memcpy(buf + 48, "chosen", 7);
		PUT32(buf, 56, 9); /* FDT_END */
		CHECK(fdt_prop(buf, "/chosen", "x", &len) == NULL);

		/* Unterminated node name reaching struct end. */
		INIT_FDT(8, 4);
		PUT32(buf, 40, 1); /* FDT_BEGIN_NODE */
		memcpy(buf + 44, "abcd", 4);
		CHECK(fdt_prop(buf, "/abcd", "x", &len) == NULL);

		/* Property length past the end of the struct block. */
		INIT_FDT(20, 4);
		PUT32(buf, 40, 1);  /* FDT_BEGIN_NODE "" */
		PUT32(buf, 48, 3);  /* FDT_PROP */
		PUT32(buf, 52, 64); /* plen > rem */
		PUT32(buf, 56, 0);  /* nameoff */
		CHECK(fdt_prop(buf, "/", "x", &len) == NULL);

		/* Property nameoff past the strings block, and unterminated string. */
		INIT_FDT(24, 4);
		PUT32(buf, 40, 1);  /* FDT_BEGIN_NODE "" */
		PUT32(buf, 48, 3);  /* FDT_PROP */
		PUT32(buf, 52, 0);  /* plen */
		PUT32(buf, 56, 99); /* nameoff past strings_size */
		PUT32(buf, 60, 9);  /* FDT_END */
		CHECK(fdt_prop(buf, "/", "x", &len) == NULL);

		PUT32(buf, 56, 0);
		memcpy(buf + 64, "xxxx", 4); /* no NUL in strings block */
		CHECK(fdt_prop(buf, "/", "xxxx", &len) == NULL);
#undef PUT32
#undef INIT_FDT
	}

	puts(failures ? "board_test: FAILED" : "board_test: ok");
	return failures != 0;
}
