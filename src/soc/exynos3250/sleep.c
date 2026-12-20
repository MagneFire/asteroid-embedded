#include "asteroid.h"
#include "sched.h"

bool cpu_idle_init(void)
{
	return true;
}

/* Masked: an event before this point is seen here, one after it ends the wfi. */
void cpu_idle(bool deep)
{
	__asm__ volatile("cpsid i" ::: "memory");
	if (!sched_pending())
		wfi();
	__asm__ volatile("cpsie i" ::: "memory");
}

void cpu_idle_limit(enum idle_level level)
{
}

void cpu_idle_stats(uint32_t *collapses, uint32_t *cluster_collapses, uint32_t *bailouts)
{
	*collapses = *cluster_collapses = *bailouts = 0;
}
