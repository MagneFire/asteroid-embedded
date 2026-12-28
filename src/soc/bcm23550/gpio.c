/* GPIO: four banks of 32 pins, each with its own interrupt. A pin can
 * only raise one on an edge, so a level interrupt is taken on the edge
 * that leads to that level, and a line that stays there is its driver's
 * to notice. Which ball a GPIO is on, its pull and its drive are the
 * pad's settings: u-boot has muxed the pads for this board and the board
 * table changes the ones it lists, so gpio_config only sets the
 * direction. */
#include "asteroid.h"
#include "sched.h"

#define GPOR(b)         (GPIO_BASE + 0x000 + 4 * (b))
#define GPIR(b)         (GPIO_BASE + 0x020 + 4 * (b))
#define GPORS(b)        (GPIO_BASE + 0x040 + 4 * (b))
#define GPORC(b)        (GPIO_BASE + 0x060 + 4 * (b))
#define ISR(b)          (GPIO_BASE + 0x080 + 4 * (b))
#define IMR(b)          (GPIO_BASE + 0x0a0 + 4 * (b))
#define IMRC(b)         (GPIO_BASE + 0x0c0 + 4 * (b))
#define GPCTR(n)        (GPIO_BASE + 0x100 + 4 * (n))
#define GPPLSR(b)       (GPIO_BASE + 0x500 + 4 * (b))
#define GPPWR           (GPIO_BASE + 0x520)
#define GPPWR_KEY       0x00a5a501u
#define GPCTR_INPUT     BIT(0)
#define GPCTR_ITR_SHIFT 3
#define GPCTR_ITR_MASK  (3u << GPCTR_ITR_SHIFT)
#define ITR_RISING      1u
#define ITR_FALLING     2u
#define ITR_BOTH        3u

#define BANKS   (GPIO_COUNT / 32)
#define BANK(n) ((n) / 32)
#define PIN(n)  BIT((n) % 32)

/* Kona ignores GPORS/GPORC while a pin is configured as input. Remember any
 * level written before gpio_config(..., GPIO_OUTPUT, ...) and apply it once
 * output mode is enabled. */
static uint32_t pending_out[BANKS], pending_valid[BANKS];

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
	if (n >= GPIO_COUNT)
		return;
	uint32_t flags = irq_save();
	uint32_t ctr = readl(GPCTR(n));
	writel(dir == GPIO_OUTPUT ? ctr & ~GPCTR_INPUT : ctr | GPCTR_INPUT, GPCTR(n));
	if (dir == GPIO_OUTPUT && (pending_valid[BANK(n)] & PIN(n))) {
		uint32_t v = pending_out[BANK(n)] & PIN(n);
		pending_valid[BANK(n)] &= ~PIN(n);
		writel(PIN(n), v ? GPORS(BANK(n)) : GPORC(BANK(n)));
	}
	irq_restore(flags);
}

unsigned gpio_get(unsigned n)
{
	if (n >= GPIO_COUNT)
		return 0;
	uint32_t in = readl(GPCTR(n)) & GPCTR_INPUT;
	return !!(readl(in ? GPIR(BANK(n)) : GPOR(BANK(n))) & PIN(n));
}

void gpio_set(unsigned n, unsigned v)
{
	if (n >= GPIO_COUNT)
		return;
	uint32_t flags = irq_save();
	if (readl(GPCTR(n)) & GPCTR_INPUT) {
		pending_valid[BANK(n)] |= PIN(n);
		if (v)
			pending_out[BANK(n)] |= PIN(n);
		else
			pending_out[BANK(n)] &= ~PIN(n);
	} else {
		pending_valid[BANK(n)] &= ~PIN(n);
		writel(PIN(n), v ? GPORS(BANK(n)) : GPORC(BANK(n)));
	}
	irq_restore(flags);
}

/* The pin's control word, with the output latch (bit 16), the level at
 * the pin (17) and its interrupt's mask (18). */
uint32_t gpio_read_raw_config(unsigned gpio)
{
	if (gpio >= GPIO_COUNT)
		return 0;
	uint32_t latch = !!(readl(GPOR(BANK(gpio))) & PIN(gpio)),
		 level = !!(readl(GPIR(BANK(gpio))) & PIN(gpio)),
		 masked = !!(readl(IMR(BANK(gpio))) & PIN(gpio));
	return (readl(GPCTR(gpio)) & 0xffff) | latch << 16 | level << 17 | masked << 18;
}

#define MAX_PIN_IRQS 12

static struct {
	unsigned pin;
	void (*fn)(unsigned n);
} pin_irqs[MAX_PIN_IRQS];

static unsigned npin_irqs;

/* The edge is acknowledged before its handler, so that one arriving
 * while it runs is kept. */
static void bank_irq(unsigned bank)
{
	uint32_t pending = readl(ISR(bank)) & ~readl(IMR(bank));
	sched_irq();
	for (unsigned i = 0; i < npin_irqs; i++) {
		unsigned n = pin_irqs[i].pin;
		if (BANK(n) != bank || !(pending & PIN(n)))
			continue;
		writel(PIN(n), ISR(bank));
		irq_last = IRQ_LAST_GPIO + n;
		pin_irqs[i].fn(n);
		pending &= ~PIN(n);
	}
	if (pending) {
		writel(readl(IMR(bank)) | pending, IMR(bank));
		writel(pending, ISR(bank));
	}
}

static void bank0_irq(void)
{
	bank_irq(0);
}

static void bank1_irq(void)
{
	bank_irq(1);
}

static void bank2_irq(void)
{
	bank_irq(2);
}

static void bank3_irq(void)
{
	bank_irq(3);
}

/* The banks are locked against writes until the key and their own
 * register open them. */
void gpio_init(void)
{
	for (unsigned b = 0; b < BANKS; b++) {
		writel(GPPWR_KEY, GPPWR);
		writel(0, GPPLSR(b));
	}
	for (unsigned b = 0; b < BANKS; b++) {
		writel(~0u, IMR(b));
		writel(~0u, ISR(b));
	}
}

void gpio_irq_init(void)
{
	irq_attach(IRQ_GPIO0, bank0_irq);
	irq_attach(IRQ_GPIO1, bank1_irq);
	irq_attach(IRQ_GPIO2, bank2_irq);
	irq_attach(IRQ_GPIO3, bank3_irq);
}

void gpio_irq_config(unsigned n, unsigned type, void (*fn)(unsigned n))
{
	static const uint8_t edges[] = {
		[GPIO_IRQ_LEVEL_LOW] = ITR_FALLING,    [GPIO_IRQ_LEVEL_HIGH] = ITR_RISING,
		[GPIO_IRQ_EDGE_FALLING] = ITR_FALLING, [GPIO_IRQ_EDGE_RISING] = ITR_RISING,
		[GPIO_IRQ_EDGE_BOTH] = ITR_BOTH,
	};
	if (n >= GPIO_COUNT || type >= ARRAY_SIZE(edges) || !fn)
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
	writel(readl(IMR(BANK(n))) | PIN(n), IMR(BANK(n)));
	writel((readl(GPCTR(n)) & ~GPCTR_ITR_MASK) | (uint32_t)edges[type] << GPCTR_ITR_SHIFT,
	       GPCTR(n));
	writel(PIN(n), ISR(BANK(n)));
	irq_restore(flags);
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	if (gpio >= GPIO_COUNT)
		return;
	if (enabled) {
		writel(PIN(gpio), IMRC(BANK(gpio)));
		return;
	}
	uint32_t flags = irq_save();
	writel(readl(IMR(BANK(gpio))) | PIN(gpio), IMR(BANK(gpio)));
	irq_restore(flags);
}

void gpio_irq_ack(unsigned n)
{
	if (n < GPIO_COUNT)
		writel(PIN(n), ISR(BANK(n)));
}
