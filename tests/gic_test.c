/* Which core the shared interrupts are routed to: the distributor's
 * private targets read as the reading core's bit, or as 0. And which
 * interrupts reach their handler. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "check.h"

#define GICD_TYPER     (GICD_BASE + 0x004)
#define GICD_ITARGETSR (GICD_BASE + 0x800)
#define GICD_ISENABLER (GICD_BASE + 0x100)
#define GICC_IAR       (GICC_BASE + 0x00c)
#define GIC_WORDS      24 /* 96 interrupts */
#define PRIVATE_WORDS  8

void irq_handler(const uint32_t *frame);

static uint32_t targets[GIC_WORDS];
static uint32_t typer = GIC_WORDS / 8 - 1;
static uint32_t enable_address, enable_bits, pending;
static unsigned private_writes;

uint32_t readl(uint32_t address)
{
	if (address == GICD_TYPER)
		return typer;
	if (address == GICC_IAR)
		return pending;
	if (address >= GICD_ITARGETSR && address < GICD_ITARGETSR + sizeof targets)
		return targets[(address - GICD_ITARGETSR) / 4];
	return 0;
}

void writel(uint32_t value, uint32_t address)
{
	if (address >= GICD_ISENABLER && address < GICD_ISENABLER + 0x80) {
		enable_address = address;
		enable_bits = value;
	}
	if (address < GICD_ITARGETSR || address >= GICD_ITARGETSR + sizeof targets)
		return;
	unsigned word = (address - GICD_ITARGETSR) / 4;
	if (word < PRIVATE_WORDS)
		private_writes++;
	targets[word] = value;
}

static void check_routed(unsigned word, uint32_t private_targets, uint32_t shared)
{
	memset(targets, 0, sizeof targets);
	targets[word] = private_targets;
	irq_ctrl_init();
	for (unsigned i = PRIVATE_WORDS; i < GIC_WORDS; i++)
		CHECK(targets[i] == shared);
	CHECK(!private_writes);
}

static unsigned handled;

static void count_handled(void)
{
	handled++;
}

static bool is_delivered(unsigned irq)
{
	uint32_t frame[6] = { 0 };
	handled = enable_address = 0;
	irq_attach(irq, count_handled);
	pending = irq;
	irq_handler(frame);
	irq_detach(irq);
	return handled == 1 && enable_address == GICD_ISENABLER + irq / 32 * 4 &&
	       enable_bits == 1u << irq % 32;
}

static void check_limit(void)
{
	CHECK(is_delivered(95) && !is_delivered(96));
	typer = 11;
	irq_ctrl_init();
	CHECK(is_delivered(139) && is_delivered(339) && is_delivered(383) && !is_delivered(384));
	/* More interrupts than there are handlers. */
	typer = 31;
	irq_ctrl_init();
	CHECK(is_delivered(339) && !is_delivered(384) && !is_delivered(1000));
}

int main(void)
{
	check_routed(0, 0x01010101, 0x01010101);
	check_routed(0, 0x10101010, 0x10101010);
	/* The secure world's own interrupts read as 0. */
	check_routed(4, 0x02020000, 0x02020202);
	check_routed(0, 0, 0x01010101);
	check_limit();
	puts(failures ? "gic_test: FAILED" : "gic_test: ok");
	return failures != 0;
}
