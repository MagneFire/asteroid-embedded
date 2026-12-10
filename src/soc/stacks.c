#include "soc/stacks.h"

#if __ARM_ARCH_PROFILE == 'M'
extern uint32_t __stack_bottom[], __stack_top[];

const struct stack_area stack_areas[] = {
	{ .name = "main", .bottom = __stack_bottom, .top = __stack_top },
};
#else
extern uint32_t __stack_svc_bottom[], __stack_svc_top[], __stack_irq_bottom[], __stack_irq_top[],
	__stack_abt_bottom[], __stack_abt_top[], __stack_und_bottom[], __stack_und_top[],
	__stack_fiq_bottom[], __stack_fiq_top[];

const struct stack_area stack_areas[] = {
	{ "svc", __stack_svc_bottom, __stack_svc_top, 0x10000 },
	{ "irq", __stack_irq_bottom, __stack_irq_top, 0x1000 },
	{ "abt", __stack_abt_bottom, __stack_abt_top, 0x1000 },
	{ "und", __stack_und_bottom, __stack_und_top, 0x1000 },
	{ "fiq", __stack_fiq_bottom, __stack_fiq_top, 0x1000 },
};
#endif

const unsigned stack_area_count = sizeof stack_areas / sizeof stack_areas[0];

uint32_t stack_area_get_peak(const struct stack_area *area)
{
	const volatile uint32_t *word = area->bottom;
	while (word < area->top && *word == STACK_FILL)
		word++;
	return (uint32_t)((uintptr_t)area->top - (uintptr_t)word);
}

const struct stack_area *stack_area_find_guard(uint32_t addr)
{
	for (unsigned i = 0; i < stack_area_count; i++) {
		uint32_t bottom = (uint32_t)(uintptr_t)stack_areas[i].bottom;
		if (addr < bottom && addr >= bottom - stack_areas[i].guard_bytes)
			return &stack_areas[i];
	}
	return 0;
}
