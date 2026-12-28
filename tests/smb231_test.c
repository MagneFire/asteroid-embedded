#include <stdio.h>
#include <string.h>
#include "board/board.h"
#include "soc/charger_smb231.c"
#include "check.h"

static const struct board_reg setup[] = {
	{ 0x00, 7 << 2, 2 << 2 },
	{ 0x03, 0xff, 0x16 },
};

static const struct board chip_board = {
	.charger = { .i2c = { .bus = 4, .addr = 0x12 },
		     .irq = 49,
		     .mpm = 11,
		     .suspend = 30,
		     .setup = setup,
		     .setup_n = 2,
		     .irqs_awake = 0xbb,
		     .irqs_asleep = 0x21,
		     .cmd1 = 1,
		     .cell_mah = 300 },
};
static const struct board pmic_board = {
	.charger = { .i2c = { .bus = 4, .addr = 0x12 },
		     .irq = 49,
		     .mpm = 11,
		     .setup = setup,
		     .setup_n = 2,
		     .irqs_awake = 0xbb,
		     .irqs_asleep = 0x21,
		     .cmd1 = 1,
		     .cell_mah = 300,
		     .pmic_charger_off = true,
		     .cable_from_pmic = true },
};
const struct board *board = &chip_board;

static uint8_t regs[0x40];
static bool answers, usb, usb_irq;
static uint8_t usb_susp;
static uint32_t now, xfers, suspend_sets, gpio0_sets, stat_irqs, vbus_irqs;

uint32_t time_ms(void)
{
	return now;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	CHECK(bus == 4 && addr == 0x12 && wn >= 1);
	xfers++;
	if (!answers)
		return -1;
	if (wn == 2)
		regs[w[0]] = w[1];
	for (unsigned i = 0; i < rn; i++)
		r[i] = regs[w[0] + i];
	return 0;
}

void gpio_set(unsigned n, unsigned v)
{
	if (n == 0)
		gpio0_sets++;
	if (n == 30 && v)
		suspend_sets++;
}

void gpio_irq_config(unsigned n, unsigned type, void (*fn)(unsigned n))
{
	CHECK(n == 49 && fn == stat_edge);
	stat_irqs++;
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
	CHECK(pin == 11);
}

uint8_t pmic_read(uint32_t addr)
{
	CHECK(addr == LBC_USB_SUSP);
	return usb_susp;
}

void pmic_write(uint32_t addr, uint8_t val)
{
	CHECK(addr == LBC_USB_SUSP);
	usb_susp = val;
}

bool vbus_is_present(void)
{
	return usb;
}

void vbus_irq_init(void)
{
	vbus_irqs++;
}

bool vbus_take_irq(void)
{
	bool r = usb_irq;
	usb_irq = false;
	return r;
}

uint32_t pmic_measure_battery_mv(void)
{
	return 3900;
}

bool hub_has_timepiece(void)
{
	return false;
}

void power_off_arm(void)
{
}

void power_timepiece(void)
{
	CHECK(!"timepiece");
	for (;;)
		;
}

void reboot(void)
{
	CHECK(!"reboot");
	for (;;)
		;
}

static void chip_reset(void)
{
	memset(regs, 0, sizeof regs);
	regs[I2C_COMM_CFG] = 1;
}

static void restart(const struct board *b)
{
	board = b;
	ready = configured = cable_now = cable_told = irq_seen = have_seen = fresh = stale = false;
	keeps_settings = asleep = nv_known = trimmed = gauge_asked = false;
	poll_t = gauge_ask_t = errors = empty_polls = quiet_polls = plug_t = 0;
	usb_susp = 0;
	suspend_sets = gpio0_sets = stat_irqs = vbus_irqs = 0;
	chip_reset();
}

static bool set_up(void)
{
	return (regs[0x00] & (7 << 2)) == 2 << 2 && regs[0x03] == 0x16 &&
	       regs[IRQ_CFG] == (asleep ? 0x21 : 0xbb) && (regs[CMD0] & CMD0_CHARGE) &&
	       !(regs[CMD0] & CMD0_SUSPEND);
}

int main(void)
{
	restart(&chip_board);
	answers = true;
	smb231_init();
	CHECK(ready && configured && set_up() && suspend_sets == 1 && gpio0_sets == 0);
	CHECK(smb231_cable() && !errors);
	smb231_cable_irq_init();
	CHECK(stat_irqs == 1 && vbus_irqs == 0);
	CHECK(!smb231_cable_irq());
	chip_reset();
	regs[STATUS_A] = STATUS_A_UV;
	stat_edge(49);
	now += 10;
	CHECK(smb231_cable_irq() && !smb231_cable());
	CHECK(configured && set_up() && !errors);

	restart(&chip_board);
	answers = false;
	smb231_init();
	CHECK(!ready);

	restart(&pmic_board);
	answers = usb = false;
	smb231_init();
	CHECK(ready && !configured && !smb231_cable() && gpio0_sets == 0 && suspend_sets == 0);
	CHECK(usb_susp == 1);
	smb231_cable_irq_init();
	CHECK(stat_irqs == 0 && vbus_irqs == 1);
	xfers = 0;
	CHECK(!smb231_charging() && !charge_done() && xfers == 0);
	now += POLL_MS;
	smb231_poll();
	CHECK(!configured && !errors);
	CHECK(smb231_next_ms() > CABLE_POLL_MS);
	smb231_asleep(true);
	CHECK(smb231_next_ms() >= CHARGER_TASK_MS);
	smb231_asleep(false);

	usb = usb_irq = answers = true;
	chip_reset();
	CHECK(smb231_cable_irq() && smb231_cable() && !configured);
	CHECK(smb231_next_ms() <= CABLE_POLL_MS);
	now += PLUG_WAIT_MS / 2;
	smb231_poll();
	CHECK(!configured);
	now += PLUG_WAIT_MS;
	smb231_poll();
	CHECK(configured && set_up() && nv_known && !errors);
	regs[STATUS_B] = 2;
	CHECK(smb231_charging());

	usb = false;
	usb_irq = true;
	answers = false;
	CHECK(smb231_cable_irq() && !smb231_cable() && !configured);
	xfers = 0;
	CHECK(!smb231_charging() && xfers == 0);
	now += POLL_MS;
	smb231_poll();
	CHECK(!errors && !configured);
	smb231_asleep(true);
	CHECK(!errors);

	if (failures)
		printf("%d failures\n", failures);
	return failures != 0;
}
