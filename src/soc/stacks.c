#include "soc/stacks.h"

#if __ARM_ARCH_PROFILE == 'M'
extern uint32_t __stack_bottom[], __stack_top[];

const struct stack_area stack_areas[] = {
	{ "main", __stack_bottom, __stack_top },
};
#else
extern uint32_t __stack_svc_bottom[], __stack_svc_top[], __stack_irq_bottom[], __stack_irq_top[],
	__stack_abt_bottom[], __stack_abt_top[], __stack_und_bottom[], __stack_und_top[],
	__stack_fiq_bottom[], __stack_fiq_top[];

const struct stack_area stack_areas[] = {
	{ "svc", __stack_svc_bottom, __stack_svc_top },
	{ "irq", __stack_irq_bottom, __stack_irq_top },
	{ "abt", __stack_abt_bottom, __stack_abt_top },
	{ "und", __stack_und_bottom, __stack_und_top },
	{ "fiq", __stack_fiq_bottom, __stack_fiq_top },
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
