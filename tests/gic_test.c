/* Which core the shared interrupts are routed to: the distributor's
 * private targets read as the reading core's bit, or as 0. */
#include <stdio.h>
#include <string.h>
#include "asteroid.h"
#include "check.h"

#define GICD_TYPER     (GICD_BASE + 0x004)
#define GICD_ITARGETSR (GICD_BASE + 0x800)
#define GIC_WORDS      24 /* 96 interrupts */
#define PRIVATE_WORDS  8

static uint32_t targets[GIC_WORDS];
static unsigned private_writes;

uint32_t readl(uint32_t address)
{
	if (address == GICD_TYPER)
		return GIC_WORDS / 8 - 1;
	if (address >= GICD_ITARGETSR && address < GICD_ITARGETSR + sizeof targets)
		return targets[(address - GICD_ITARGETSR) / 4];
	return 0;
}

void writel(uint32_t value, uint32_t address)
{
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

int main(void)
{
	check_routed(0, 0x01010101, 0x01010101);
	check_routed(0, 0x10101010, 0x10101010);
	/* The secure world's own interrupts read as 0. */
	check_routed(4, 0x02020000, 0x02020202);
	check_routed(0, 0, 0x01010101);
	puts(failures ? "gic_test: FAILED" : "gic_test: ok");
	return failures != 0;
}
