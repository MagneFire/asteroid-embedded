/* hoki's BG coprocessor. */
#include "asteroid.h"

#define WDT_BARK_MS 7000
#define WDT_BITE_MS 250
#define SLEEP_MS    50

int main(void);

void soc_fail(const uint32_t *frame)
{
	irq_disable();
	gpio_set(PAD_CRASHED, 1);
	gpio_config(PAD_CRASHED, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	/* The watchdog ends it, unless the AP resets the chip first. */
	for (;;)
		;
}

static bool has_work(void)
{
	return false;
}

int main(void)
{
	clk_init();
	timer_init();
	irq_enable();
	wdt_arm(WDT_BARK_MS, WDT_BITE_MS, NULL);
	for (;;) {
		wdt_feed();
		timer_sleep(SLEEP_MS, has_work);
	}
}
