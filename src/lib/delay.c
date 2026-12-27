#include "asteroid.h"

#define FEED_MS 10

void delay_ms_fed(uint32_t duration_ms)
{
	while (duration_ms) {
		uint32_t step = duration_ms < FEED_MS ? duration_ms : FEED_MS;
		delay_ms(step);
		wdt_feed();
		duration_ms -= step;
	}
}
