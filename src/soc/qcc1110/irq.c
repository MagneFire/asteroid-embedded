#include "asteroid.h"

#define ICSR_ACTIVE_MASK 0x3fu
#define EXCEPTION_IRQ0   16

static void (*handlers[SOC_IRQS])(void);
static volatile uint32_t irq_count;

void irq_dispatch(void);

unsigned irq_read_exception(void)
{
	return readl(SCB_ICSR) & ICSR_ACTIVE_MASK;
}

unsigned irq_read_active(void)
{
	return irq_read_exception() - EXCEPTION_IRQ0;
}

uint32_t irq_get_count(void)
{
	return irq_count;
}

void irq_dispatch(void)
{
	unsigned irq_id = irq_read_active();
	irq_count++;
	if (irq_id < SOC_IRQS && handlers[irq_id])
		handlers[irq_id]();
	else if (irq_id < SOC_IRQS)
		irq_mask(irq_id);
}

void irq_attach(unsigned irq_id, void (*handler)(void))
{
	handlers[irq_id] = handler;
	writel(BIT(irq_id), NVIC_ICPR);
	irq_unmask(irq_id);
}

void irq_mask(unsigned irq_id)
{
	writel(BIT(irq_id), NVIC_ICER);
}

void irq_unmask(unsigned irq_id)
{
	writel(BIT(irq_id), NVIC_ISER);
}

#ifdef __arm__
void irq_enable(void)
{
	__asm__ volatile("cpsie i" ::: "memory");
}

void irq_disable(void)
{
	__asm__ volatile("cpsid i" ::: "memory");
}

uint32_t irq_save(void)
{
	uint32_t primask;
	__asm__ volatile("mrs %0, primask\n\tcpsid i" : "=r"(primask)::"memory");
	return primask;
}

void irq_restore(uint32_t cpsr)
{
	__asm__ volatile("msr primask, %0" ::"r"(cpsr) : "memory");
}
#endif
