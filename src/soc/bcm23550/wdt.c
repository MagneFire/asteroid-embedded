/* The watchdog is the firmware's own. The chip's belongs to the secure
 * world and aborts on non-secure access, so a channel of the hub timer
 * stands in: its interrupt is the bark, and a main loop that is still
 * not fed by the bite time is a fatal reset. A hang with interrupts
 * masked is not caught. While the tick runs it pushes the channel back,
 * so that it only fires for a bark. */
#include "asteroid.h"

/* timer.c's. */
void hub_timer_arm(unsigned ch, uint32_t ms);
void hub_timer_stop(unsigned ch);
bool hub_timer_fired(unsigned ch);

#define CHANNEL 1

static void (*bark_fn)(void);
static uint32_t bark_ms, bite_ms, fed_at, armed_at;
static bool armed, barked;

void wdt_feed(void)
{
	fed_at = time_ms();
	barked = false;
}

/* From an interrupt. */
static void check(void)
{
	if (!armed)
		return;
	uint32_t now = time_ms(), gone = now - fed_at;
	if (gone >= bite_ms)
		reboot_fatal("watchdog");
	if (gone >= bark_ms && !barked) {
		barked = true;
		if (bark_fn)
			bark_fn();
	}
	armed_at = now;
	hub_timer_arm(CHANNEL, gone < bark_ms ? bark_ms - gone : bite_ms - gone);
}

static void bark_irq(void)
{
	if (hub_timer_fired(CHANNEL))
		check();
}

void wdt_tick(void)
{
	if (armed && time_ms() - armed_at >= bark_ms / 3)
		check();
}

void wdt_arm(uint32_t bark, uint32_t bite, void (*fn)(void))
{
	uint32_t flags = irq_save();
	if (fn)
		bark_fn = fn;
	bark_ms = bark;
	bite_ms = bite > bark ? bite : bark;
	wdt_feed();
	armed_at = fed_at;
	armed = true;
	hub_timer_arm(CHANNEL, bark_ms);
	irq_attach(IRQ_HUB_TIMER1, bark_irq);
	irq_restore(flags);
}

void wdt_stop(void)
{
	uint32_t flags = irq_save();
	armed = false;
	hub_timer_stop(CHANNEL);
	irq_restore(flags);
}
