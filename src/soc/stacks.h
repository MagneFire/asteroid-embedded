/* The firmware's stacks. start.S fills each with STACK_FILL at boot, so
 * the most a stack has held is how far up the fill has been overwritten. */
#ifndef STACKS_H
#define STACKS_H

#define STACK_FILL 0xa5a5a5a5
/* What a fault handler needs on the stack: with less left, an M-profile
 * fault starts over at the top of the stack. */
#define STACK_FAULT_ROOM 1024

#ifndef __ASSEMBLER__
#include <stdint.h>

struct stack_area {
	const char *name;
	uint32_t *bottom, *top;
};

extern const struct stack_area stack_areas[];
extern const unsigned stack_area_count;
uint32_t stack_area_get_peak(const struct stack_area *area);
#endif
#endif
