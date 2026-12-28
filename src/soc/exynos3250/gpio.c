/* GPIO on the two pin controllers; a pin raises an interrupt only in function 0xf. */
#include "asteroid.h"

#define CON(b)  ((b)->base + (b)->off)
#define DAT(b)  ((b)->base + (b)->off + 0x4u)
#define PUD(b)  ((b)->base + (b)->off + 0x8u)
#define DRV(b)  ((b)->base + (b)->off + 0xcu)
#define ECON(b) ((b)->base + ((b)->wkup ? 0xe00u : 0x700u) + (unsigned)(b)->eint)
#define EMSK(b) ((b)->base + ((b)->wkup ? 0xf00u : 0x900u) + (unsigned)(b)->eint)
#define EPND(b) ((b)->base + ((b)->wkup ? 0xf40u : 0xa00u) + (unsigned)(b)->eint)

#define FUNC_INPUT  0x0u
#define FUNC_OUTPUT 0x1u
#define FUNC_EINT   0xfu
#define NO_EINT     (-1)

struct bank {
	uint32_t base;
	uint16_t off;
	int8_t eint;
	uint8_t pins;
	bool wkup;
};

static const struct bank banks[BANK_COUNT] = {
	[BANK_GPA0] = { PINCTRL0_BASE, 0x000, 0x00, 8, false },
	[BANK_GPA1] = { PINCTRL0_BASE, 0x020, 0x04, 6, false },
	[BANK_GPB] = { PINCTRL0_BASE, 0x040, 0x08, 8, false },
	[BANK_GPC0] = { PINCTRL0_BASE, 0x060, 0x0c, 5, false },
	[BANK_GPC1] = { PINCTRL0_BASE, 0x080, 0x10, 5, false },
	[BANK_GPD0] = { PINCTRL0_BASE, 0x0a0, 0x14, 4, false },
	[BANK_GPD1] = { PINCTRL0_BASE, 0x0c0, 0x18, 4, false },
	[BANK_GPE0] = { PINCTRL1_BASE, 0x120, NO_EINT, 8, false },
	[BANK_GPE1] = { PINCTRL1_BASE, 0x140, NO_EINT, 8, false },
	[BANK_GPE2] = { PINCTRL1_BASE, 0x180, NO_EINT, 3, false },
	[BANK_GPK0] = { PINCTRL1_BASE, 0x040, 0x08, 8, false },
	[BANK_GPK1] = { PINCTRL1_BASE, 0x060, 0x0c, 7, false },
	[BANK_GPK2] = { PINCTRL1_BASE, 0x080, 0x10, 7, false },
	[BANK_GPL0] = { PINCTRL1_BASE, 0x0c0, 0x18, 4, false },
	[BANK_GPM0] = { PINCTRL1_BASE, 0x260, 0x24, 8, false },
	[BANK_GPM1] = { PINCTRL1_BASE, 0x280, 0x28, 7, false },
	[BANK_GPM2] = { PINCTRL1_BASE, 0x2a0, 0x2c, 5, false },
	[BANK_GPM3] = { PINCTRL1_BASE, 0x2c0, 0x30, 8, false },
	[BANK_GPM4] = { PINCTRL1_BASE, 0x2e0, 0x34, 8, false },
	[BANK_GPX0] = { PINCTRL1_BASE, 0xc00, 0x00, 8, true },
	[BANK_GPX1] = { PINCTRL1_BASE, 0xc20, 0x04, 8, true },
	[BANK_GPX2] = { PINCTRL1_BASE, 0xc40, 0x08, 8, true },
	[BANK_GPX3] = { PINCTRL1_BASE, 0xc60, 0x0c, 8, true },
};

static const struct bank *bank_of(unsigned n)
{
	unsigned b = n / 8;
	if (n >= GPIO_COUNT || b < BANK_GPA0 || b >= BANK_COUNT || n % 8 >= banks[b].pins)
		return NULL;
	return &banks[b];
}

static void field(uint32_t reg, unsigned pin, unsigned width, uint32_t v)
{
	uint32_t mask = ((1u << width) - 1) << (pin * width);
	writel((readl(reg) & ~mask) | (v << (pin * width) & mask), reg);
}

#define CON_PDN(bank) ((bank)->base + (bank)->off + 0x10u)
#define PUD_PDN(bank) ((bank)->base + (bank)->off + 0x14u)

enum {
	PDN_LOW,
	PDN_HIGH,
	PDN_INPUT,
	PDN_KEEP
};

/* Others are inputs pulled down. */
static const struct {
	uint8_t pin, count, state, pull;
} sleep_pins[] = {
	{ GPA0(0), 1, PDN_INPUT, GPIO_PULL_NONE }, /* Bluetooth's UART */
	{ GPA0(1), 1, PDN_HIGH, GPIO_PULL_NONE },
	{ GPA0(2), 1, PDN_INPUT, GPIO_PULL_NONE },
	{ GPA0(3), 1, PDN_HIGH, GPIO_PULL_NONE },
	{ GPA0(6), 2, PDN_INPUT, GPIO_PULL_NONE },
	{ GPA1(2), 2, PDN_INPUT, GPIO_PULL_NONE },
	{ GPB(1), 1, PDN_HIGH, GPIO_PULL_NONE }, /* the hub's chip select */
	{ GPD0(2), 2, PDN_INPUT, GPIO_PULL_NONE },
	{ GPD1(0), 4, PDN_INPUT, GPIO_PULL_NONE },
	{ GPE0(0), 1, PDN_KEEP, GPIO_PULL_NONE }, /* Bluetooth's enable */
	{ GPE0(1), 1, PDN_KEEP, GPIO_PULL_DOWN }, /* the panel's reset */
	{ GPE0(6), 1, PDN_LOW, GPIO_PULL_NONE },
	{ GPE1(1), 1, PDN_KEEP, GPIO_PULL_NONE }, /* the PMIC's warm reset */
	{ GPE1(7), 1, PDN_INPUT, GPIO_PULL_NONE },
	{ GPE2(0), 3, PDN_INPUT, GPIO_PULL_NONE },
	{ GPK0(0), 1, PDN_INPUT, GPIO_PULL_DOWN },
	{ GPK0(1), 1, PDN_INPUT, GPIO_PULL_NONE },
	{ GPK0(2), 1, PDN_LOW, GPIO_PULL_NONE },
	{ GPK0(3), 4, PDN_INPUT, GPIO_PULL_NONE },
	{ GPIO_PIN(BANK_GPK1, 1), 1, PDN_INPUT, GPIO_PULL_NONE },
	{ GPIO_PIN(BANK_GPK1, 3), 4, PDN_INPUT, GPIO_PULL_NONE },
	{ GPIO_PIN(BANK_GPL0, 0), 4, PDN_INPUT, GPIO_PULL_NONE },
	{ GPM4(0), 4, PDN_INPUT, GPIO_PULL_NONE },
};

static struct {
	uint32_t con, dat, pud, drv, econ, emsk;
} kept[BANK_COUNT];

/* Drive levels 1x, 2x, 3x, 4x are codes 0, 2, 1, 3. */
static uint32_t drive_code(unsigned ma)
{
	return ma <= 2 ? 0 : ma <= 4 ? 2 : ma <= 6 ? 1 : 3;
}

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
	const struct bank *b = bank_of(n);
	if (!b)
		return;
	unsigned pin = n % 8;
	uint32_t flags = irq_save();
	field(PUD(b), pin, 2, pull);
	field(DRV(b), pin, 2, drive_code(drive_ma));
	field(CON(b), pin, 4, func ? func : dir == GPIO_OUTPUT ? FUNC_OUTPUT : FUNC_INPUT);
	irq_restore(flags);
}

unsigned gpio_get(unsigned n)
{
	const struct bank *b = bank_of(n);
	return b ? (readl(DAT(b)) >> (n % 8)) & 1 : 0;
}

void gpio_set(unsigned n, unsigned v)
{
	const struct bank *b = bank_of(n);
	if (!b)
		return;
	uint32_t flags = irq_save();
	field(DAT(b), n % 8, 1, v ? 1 : 0);
	irq_restore(flags);
}

/* Function 3:0, level 4, pull 6:5, drive 8:7, then EINT mask 9, pending 10, type 13:11. */
uint32_t gpio_read_raw_config(unsigned gpio)
{
	const struct bank *bank = bank_of(gpio);
	if (!bank)
		return 0;
	unsigned pin = gpio % 8;
	uint32_t config =
		(readl(CON(bank)) >> (pin * 4) & 0xf) | (readl(DAT(bank)) >> pin & 1) << 4 |
		(readl(PUD(bank)) >> (pin * 2) & 3) << 5 | (readl(DRV(bank)) >> (pin * 2) & 3) << 7;
	if (bank->eint != NO_EINT)
		config |= (readl(EMSK(bank)) >> pin & 1) << 9 |
			  (readl(EPND(bank)) >> pin & 1) << 10 |
			  (readl(ECON(bank)) >> (pin * 4) & 7) << 11;
	return config;
}

#define MAX_PIN_IRQS 12

static struct {
	unsigned pin;
	void (*fn)(unsigned n);
} pin_irqs[MAX_PIN_IRQS];

static unsigned npin_irqs;

static unsigned gic_line(unsigned n)
{
	unsigned b = n / 8;
	if (b == BANK_GPX0)
		return IRQ_GPX0(n % 8);
	if (b == BANK_GPX1)
		return IRQ_GPX1(n % 8);
	if (b == BANK_GPX2 || b == BANK_GPX3)
		return IRQ_GPX23;
	return banks[b].base == PINCTRL0_BASE ? IRQ_EINTG_0 : IRQ_EINTG_1;
}

/* Acknowledged before the handler, so an edge while it runs is kept. */
static void eint_irq(void)
{
	for (unsigned i = 0; i < npin_irqs; i++) {
		unsigned n = pin_irqs[i].pin;
		const struct bank *b = &banks[n / 8];
		uint32_t bit = BIT(n % 8);
		if (!(readl(EPND(b)) & bit) || (readl(EMSK(b)) & bit))
			continue;
		writel(bit, EPND(b));
		irq_last = IRQ_LAST_GPIO + n;
		pin_irqs[i].fn(n);
	}
	for (unsigned k = BANK_GPA0; k < BANK_COUNT; k++) {
		const struct bank *b = &banks[k];
		if (b->eint == NO_EINT)
			continue;
		uint32_t claimed = 0;
		for (unsigned i = 0; i < npin_irqs; i++)
			if (pin_irqs[i].pin / 8 == k)
				claimed |= BIT(pin_irqs[i].pin % 8);
		uint32_t stray = readl(EPND(b)) & ~readl(EMSK(b)) & ~claimed & 0xffu;
		if (stray) {
			writel(readl(EMSK(b)) | stray, EMSK(b));
			writel(stray, EPND(b));
		}
	}
}

/* The gpx banks keep their settings. */
void gpio_sleep_save(void)
{
	for (unsigned k = BANK_GPA0; k < BANK_GPX0; k++) {
		const struct bank *bank = &banks[k];
		uint32_t all = (1u << (2 * bank->pins)) - 1;
		kept[k].con = readl(CON(bank));
		kept[k].dat = readl(DAT(bank));
		kept[k].pud = readl(PUD(bank));
		kept[k].drv = readl(DRV(bank));
		if (bank->eint != NO_EINT) {
			kept[k].econ = readl(ECON(bank));
			kept[k].emsk = readl(EMSK(bank));
		}
		writel(all & 0xaaaau, CON_PDN(bank));
		writel(all & 0x5555u, PUD_PDN(bank));
	}
	for (unsigned i = 0; i < ARRAY_SIZE(sleep_pins); i++)
		for (unsigned offset = 0; offset < sleep_pins[i].count; offset++) {
			unsigned pin = sleep_pins[i].pin + offset;
			const struct bank *bank = &banks[pin / 8];
			field(CON_PDN(bank), pin % 8, 2, sleep_pins[i].state);
			field(PUD_PDN(bank), pin % 8, 2, sleep_pins[i].pull);
		}
}

/* While the pads still hold what the sleep had them do. */
void gpio_sleep_restore(void)
{
	for (unsigned k = BANK_GPA0; k < BANK_GPX0; k++) {
		const struct bank *bank = &banks[k];
		writel(kept[k].pud, PUD(bank));
		writel(kept[k].drv, DRV(bank));
		writel(kept[k].dat, DAT(bank));
		writel(kept[k].con, CON(bank));
		if (bank->eint != NO_EINT) {
			writel(kept[k].econ, ECON(bank));
			writel(kept[k].emsk, EMSK(bank));
		}
	}
}

void gpio_wake_clear(void)
{
	for (unsigned k = BANK_GPX0; k <= BANK_GPX3; k++)
		writel(readl(EPND(&banks[k])), EPND(&banks[k]));
}

void gpio_irq_init(void)
{
}

void gpio_irq_config(unsigned n, unsigned type, void (*fn)(unsigned n))
{
	const struct bank *b = bank_of(n);
	if (!b || b->eint == NO_EINT || type > GPIO_IRQ_EDGE_BOTH || !fn)
		return;
	uint32_t flags = irq_save();
	unsigned i = 0;
	while (i < npin_irqs && pin_irqs[i].pin != n)
		i++;
	if (i >= MAX_PIN_IRQS) {
		irq_restore(flags);
		log_printf("gpio: IRQ table full, dropping pin %u\n", n);
		return;
	}
	pin_irqs[i].pin = n;
	pin_irqs[i].fn = fn;
	if (i == npin_irqs)
		npin_irqs++;
	unsigned pin = n % 8;
	writel(readl(EMSK(b)) | BIT(pin), EMSK(b));
	field(ECON(b), pin, 4, type);
	field(CON(b), pin, 4, FUNC_EINT);
	writel(BIT(pin), EPND(b));
	irq_attach(gic_line(n), eint_irq);
	irq_restore(flags);
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	const struct bank *bank = bank_of(gpio);
	if (!bank || bank->eint == NO_EINT)
		return;
	uint32_t flags = irq_save();
	field(EMSK(bank), gpio % 8, 1, enabled ? 0 : 1);
	irq_restore(flags);
}

void gpio_irq_ack(unsigned n)
{
	const struct bank *b = bank_of(n);
	if (b && b->eint != NO_EINT)
		writel(BIT(n % 8), EPND(b));
}

static uint32_t wake_masked = ~0u;

uint32_t gpio_get_wake_mask(void)
{
	return wake_masked;
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
	unsigned bank_index = pin / 8;
	if (bank_index < BANK_GPX0 || bank_index > BANK_GPX3)
		return;
	uint32_t bit = BIT((bank_index - BANK_GPX0) * 8 + pin % 8);
	uint32_t flags = irq_save();
	wake_masked = level == WAKE_PIN_OFF ? wake_masked | bit : wake_masked & ~bit;
	writel(wake_masked, PMU_EINT_WAKEUP_MASK);
	irq_restore(flags);
}
