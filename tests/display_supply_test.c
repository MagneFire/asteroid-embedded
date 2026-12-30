/* A panel whose supply does not come on: no line is raised and no command sent, the backlight
 * stays dark, and frames start it again at growing intervals. */
#include <stdlib.h>
#include "board/board.h"
#include "display/display.c"
#include "check.h"

static const struct dcs_step panel_on[] = { { 0x11, 0, 0, { 0 } } };
static const struct dcs_step panel_idle_on[] = { { 0x39, 0, 0, { 0 } } };
static const struct dcs_step panel_idle_off[] = { { 0x38, 0, 0, { 0 } } };

static void backlight_set(uint8_t level);
static const struct backlight_driver test_backlight = { .set = backlight_set };

#define RESET 36
#define BIAS  33

static bool own_power_fails, own_power_on;
static unsigned own_offs;

static bool own_power(bool enabled)
{
	own_offs += !enabled;
	own_power_on = enabled && !own_power_fails;
	return !enabled || !own_power_fails;
}

static struct board test_board = {
	.panel = { .height = 320,
		   .power_on_steps = panel_on,
		   .on_n = ARRAY_SIZE(panel_on),
		   .idle_on = panel_idle_on,
		   .idle_on_n = ARRAY_SIZE(panel_idle_on),
		   .idle_off = panel_idle_off,
		   .idle_off_n = ARRAY_SIZE(panel_idle_off),
		   .reset_gpio = RESET,
		   .bias_gpio = BIAS,
		   .io_ldo = 27,
		   .io_uv = 1800000 },
	.backlight = &test_backlight,
};
const struct board *board = &test_board;
static struct qcom_chip test_chip = { .mdp3 = true };
const struct qcom_chip *chip = &test_chip;
const struct qcom_chip chip_429;

static uint32_t now = 1000000;
static bool supplied, supply_fails, off_fails;
static unsigned on_votes, off_votes, commands, idle_ons, kicks, lit, lines;

uint32_t time_ms(void)
{
	return now;
}

/* NOLINTNEXTLINE(readability-identifier-length) */
void delay_ms(uint32_t ms)
{
	now += ms;
}

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	CHECK(regulator == 27 && voltage_uv == 1800000);
	on_votes++;
	supplied = true;
	return supply_fails ? -EIO : 0;
}

int regulator_disable(uint32_t regulator)
{
	CHECK(regulator == 27);
	off_votes++;
	if (off_fails)
		return -ETIMEDOUT;
	supplied = false;
	return 0;
}

/* NOLINTNEXTLINE(readability-identifier-length) */
void delay_us(uint32_t us)
{
}

void dcache_clean_range(const void *addr, uint32_t size)
{
}

void gpio_set(unsigned gpio, unsigned value)
{
	CHECK(!value || supplied);
	lines = value ? lines | (gpio == RESET ? 1 : 2) : lines & ~(gpio == RESET ? 1u : 2u);
}

static void backlight_set(uint8_t level)
{
	lit = level;
}

int dsi_dcs_write(uint8_t cmd, const uint8_t *params, unsigned len)
{
	CHECK(!panel_unpowered);
	commands++;
	idle_ons += cmd == 0x39;
	return 0;
}

/* NOLINTNEXTLINE(readability-identifier-length) */
void dsi_low_power(bool on)
{
}

bool mdp3_wait(void (*idle)(void), uint32_t *wait_count)
{
	return true;
}

void mdp3_kick(const uint32_t *buf)
{
	kicks++;
}

void mdp3_active(void)
{
}

uint32_t readl(uint32_t addr)
{
	return 0;
}

void writel(uint32_t value, uint32_t addr)
{
}

bool mdp3_init(void)
{
	return true;
}

bool mdp3_rest(void)
{
	return true;
}

void mdp3_splash_size(uint32_t *w, uint32_t *h)
{
}

uint32_t mdp3_take_vsync_bits(void)
{
	return 0;
}

int scm_restore_sec_cfg(uint32_t device, uint32_t bank)
{
	return 0;
}

void wdt_arm(uint32_t bark_ms, uint32_t bite_ms, void (*bark)(void))
{
}

void reboot_fatal(const char *what)
{
	abort();
}

bool mdss_rest_enter(uint32_t pipe_base, uint32_t pipe_flush)
{
	return false;
}

void mdss_rest_leave(void)
{
}

bool mdss_rest_is_collapsed(void)
{
	return false;
}

enum mdss_rest_stage mdss_rest_get_stage(void)
{
	return MDSS_REST_OFF;
}

static void sleep_and_wake(void)
{
	display_sleep();
	CHECK(!supplied && !lines && !lit && !display_is_showing());
	commands = idle_ons = kicks = on_votes = 0;
	display_wake_hidden();
	display_flip_untouched();
	display_show();
}

int main(void)
{
	fb.panel_height = 320;
	display_set_brightness(100);
	sleep_and_wake();
	CHECK(supplied && lines == 3 && lit == 100 && commands == 2 && kicks == 1);
	CHECK(display_is_showing());

	supply_fails = true;
	sleep_and_wake();
	CHECK(!supplied && !lines && !commands && !kicks && !display_is_showing());
	display_set_brightness(200);
	display_set_idle(true);
	CHECK(!lit && !commands);
	/* One try at the first frame, then after 1 s, 2 s, 4 s and 8 s. */
	CHECK(on_votes == 2);
	for (unsigned i = 0; i < 160; i++, now += 100)
		display_flip_untouched();
	CHECKF(on_votes == 6, "%u votes", on_votes);
	CHECK(!kicks && !commands);

	supply_fails = false;
	now += RESTART_GAP_MAX_MS;
	display_flip_untouched();
	CHECK(supplied && lines == 3 && lit == 200 && kicks == 1 && display_is_showing());
	CHECK(idle_ons == 1);
	display_set_idle(false);

	/* Asleep with the supply missing, then awake with it back. */
	supply_fails = true;
	sleep_and_wake();
	CHECK(panel_unpowered);
	supply_fails = false;
	off_votes = 0;
	/* It may have come on after all. */
	supplied = true;
	sleep_and_wake();
	CHECK(off_votes == 1 && on_votes == 1 && kicks == 1 && lit == 200 && display_is_showing());

	/* No vote is answered: the supply may well be on, so the panel is started. */
	display_sleep();
	commands = kicks = 0;
	supply_fails = off_fails = true;
	display_wake();
	display_flip_untouched();
	CHECK(lines == 3 && lit == 200 && commands && kicks == 1 && display_is_showing());
	supply_fails = off_fails = false;

	/* The board's own order for the lines. */
	test_board.panel.power = own_power;
	test_board.backlight = NULL;
	own_power_fails = true;
	display_sleep();
	commands = kicks = 0;
	display_wake();
	display_set_brightness(50);
	display_flip_untouched();
	CHECK(!own_power_on && !commands && !kicks && !display_is_showing());
	own_offs = 0;
	display_sleep();
	CHECK(own_offs == 1 && !commands);
	display_wake();
	CHECK(!commands && !display_is_showing());
	own_power_fails = false;
	now += RESTART_GAP_MAX_MS;
	display_flip_untouched();
	CHECK(own_power_on && commands && kicks == 1 && display_is_showing());
	return failures != 0;
}
