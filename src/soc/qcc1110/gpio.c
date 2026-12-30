#include "asteroid.h"

#define PAD_CFG(pad)      (0xa0030000u + (pad) * 0x10u)
#define PAD_IO(pad)       (PAD_CFG(pad) + 4)
#define PAD_IRQ_CFG(pad)  (PAD_CFG(pad) + 8)
#define PAD_IRQ_CLR(pad)  (PAD_CFG(pad) + 0xc)
#define IRQ_PENDING(word) (0xa003052cu + (word) * 4u)
#define CFG_OUTPUT        BIT(9)
#define IO_HIGH           BIT(1)
#define IRQ_ENABLE        BIT(0)
#define SLOTS_PER_IRQ     6

/* The pads that can interrupt, by their bit in the pending words: each
 * interrupt has six of them. */
static const uint8_t slot_pads[] = {
	76, 75, 74, 73, 65, 64, 58, 57, 54, 53, 52, 35, 34, 33, 32, 25, 23, 22, 21, 6, 5, 4, 3,
	2,  71, 69, 68, 49, 48, 43, 40, 27, 26, 12, 11, 10, 14, 13, 18, 17, 16, 15, 8, 7, 1, 0,
};
static void (*pad_handlers[ARRAY_SIZE(slot_pads)])(unsigned pad);

void gpio_config(unsigned gpio, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
	writel((pull & 3) | (func & 0xf) << 2 | ((drive_ma / 2 - 1) & 7) << 6 |
		       (dir ? CFG_OUTPUT : 0),
	       PAD_CFG(gpio));
}

unsigned gpio_get(unsigned gpio)
{
	return readl(PAD_IO(gpio)) & 1;
}

void gpio_set(unsigned gpio, unsigned value)
{
	writel(value ? IO_HIGH : 0, PAD_IO(gpio));
}

static int find_slot(unsigned pad)
{
	for (unsigned i = 0; i < ARRAY_SIZE(slot_pads); i++)
		if (slot_pads[i] == pad)
			return (int)i;
	return -1;
}

static void group_irq(void)
{
	unsigned first = (irq_read_active() - IRQ_GPIO) * SLOTS_PER_IRQ;
	for (unsigned i = first; i < first + SLOTS_PER_IRQ && i < ARRAY_SIZE(slot_pads); i++) {
		unsigned pad = slot_pads[i];
		if (!(readl(IRQ_PENDING(i / 32)) & BIT(i % 32)))
			continue;
		if (pad_handlers[i] && (readl(PAD_IRQ_CFG(pad)) & IRQ_ENABLE))
			pad_handlers[i](pad);
		else
			gpio_irq_set_enabled(pad, false);
	}
}

/* Off until gpio_irq_set_enabled. */
void gpio_irq_config(unsigned gpio, unsigned type, void (*irq_fn)(unsigned gpio))
{
	static const uint8_t triggers[] = {
		[GPIO_IRQ_LEVEL_LOW] = 0x10,    [GPIO_IRQ_LEVEL_HIGH] = 0x12,
		[GPIO_IRQ_EDGE_FALLING] = 0x1a, [GPIO_IRQ_EDGE_RISING] = 0x16,
		[GPIO_IRQ_EDGE_BOTH] = 0x1e,
	};
	int slot = find_slot(gpio);
	if (slot < 0 || type >= ARRAY_SIZE(triggers))
		return;
	uint32_t state = irq_save();
	pad_handlers[slot] = irq_fn;
	gpio_irq_ack(gpio);
	writel(triggers[type], PAD_IRQ_CFG(gpio));
	(void)readl(PAD_IRQ_CFG(gpio));
	gpio_irq_ack(gpio);
	irq_attach(IRQ_GPIO + (unsigned)slot / SLOTS_PER_IRQ, group_irq);
	irq_restore(state);
}

void gpio_irq_set_enabled(unsigned gpio, bool enabled)
{
	uint32_t state = irq_save();
	uint32_t config = readl(PAD_IRQ_CFG(gpio));
	writel(enabled ? config | IRQ_ENABLE : config & ~IRQ_ENABLE, PAD_IRQ_CFG(gpio));
	(void)readl(PAD_IRQ_CFG(gpio));
	irq_restore(state);
}

void gpio_irq_ack(unsigned gpio)
{
	writel(0, PAD_IRQ_CLR(gpio));
	(void)readl(PAD_IRQ_CLR(gpio));
}
