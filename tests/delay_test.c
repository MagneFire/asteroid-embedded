/* Host test of the delay that feeds the watchdog. */
#include "asteroid.h"
#include "check.h"

static uint32_t waited, longest, feeds;

void delay_ms(uint32_t duration_ms)
{
	waited += duration_ms;
	if (duration_ms > longest)
		longest = duration_ms;
}

void wdt_feed(void)
{
	feeds++;
}

static bool waits(uint32_t duration_ms)
{
	waited = longest = feeds = 0;
	delay_ms_fed(duration_ms);
	return waited == duration_ms && longest <= 10 && feeds == (duration_ms + 9) / 10;
}

int main(void)
{
	CHECK(waits(0));
	CHECK(waits(3));
	CHECK(waits(10));
	CHECK(waits(25));
	CHECK(waits(600));
	printf("delay_test: %d failures\n", failures);
	return failures != 0;
}
