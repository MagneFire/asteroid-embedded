/* Idle is a wait for an interrupt and no more. The power manager is
 * left as u-boot set it, which by the vendor's sources holds the power
 * islands on, so any interrupt the GIC lets through ends the wait and
 * no pin has to be armed for it. */
#include "asteroid.h"
#include "sched.h"

/* Padded like the vendor's, which does not say what for. */
#define PAD ".rept 32\n mov r0, r0\n .endr\n"

static void __attribute__((noinline)) enter_wfi(void)
{
	__asm__ volatile(PAD "dmb\n wfi\n dmb\n" PAD ::: "memory");
}

bool cpu_idle_init(void)
{
	return true;
}

/* With interrupts masked, an event posted before this point is seen
 * here and one posted after it ends the wait: wfi returns for a masked
 * interrupt, and it is taken on unmasking. */
void cpu_idle(bool deep)
{
	__asm__ volatile("cpsid i" ::: "memory");
	if (!sched_pending())
		enter_wfi();
	__asm__ volatile("cpsie i" ::: "memory");
}

void cpu_idle_limit(enum idle_level level)
{
}

void wake_pin(unsigned pin, bool on, bool high)
{
}

void wake_pin_falling(unsigned pin, bool on)
{
}

void wake_pin_touch(bool on)
{
}

void cpu_idle_stats(uint32_t *collapses, uint32_t *cluster_collapses, uint32_t *bailouts)
{
	*collapses = *cluster_collapses = *bailouts = 0;
}
