#include <stdio.h>
#include <string.h>
#include "check.h"

static char buf[160];

static void reason(uint32_t rst_stat)
{
	reset_reason_format(buf, sizeof buf, rst_stat);
}

int main(void)
{
	reason(BIT(29));
	CHECK(!strcmp(buf, "software reset (status 20000000)"));

	reason(BIT(20));
	CHECK(!strncmp(buf, "watchdog reset", 14));

	reason(BIT(29) | BIT(28));
	CHECK(!strncmp(buf, "software, warm reset", 20));

	reason(BIT(16));
	CHECK(!strncmp(buf, "pin reset", 9));

	reason(BIT(0));
	CHECK(!strncmp(buf, "core warm reset", 15));

	reason(0);
	CHECK(!strncmp(buf, "other reset (status 00000000", 28));

	char small[8];
	reset_reason_format(small, sizeof small, BIT(29) | BIT(20) | BIT(16));
	CHECK(strlen(small) < sizeof small);

	if (failures)
		printf("exynos_reset_test: %d failures\n", failures);
	return failures != 0;
}
