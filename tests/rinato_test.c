#include <stdio.h>
#include <string.h>
#include "check.h"
#include "s2mps14_rtc.h"

#define MODEL24 S2MPS14_RTC_CTRL_MODEL24
#define BCD     S2MPS14_RTC_CTRL_BCD

static bool decode(uint8_t s, uint8_t m, uint8_t h, uint8_t d, uint8_t mo, uint8_t y, uint8_t ctrl,
		   uint32_t *secs, uint32_t *year)
{
	const uint8_t r[S2MPS14_RTC_N] = { s, m, h, 0, d, mo, y };
	return s2mps14_rtc_decode(r, ctrl, secs, year);
}

static void rtc(void)
{
	uint8_t r[S2MPS14_RTC_N];
	uint32_t secs = 0, year = 0;
	s2mps14_rtc_encode(1797695850, r);
	const uint8_t want[S2MPS14_RTC_N] = { 30, 57, 15 | 0x40, 0x40, 19, 12, 26 };
	CHECK(!memcmp(r, want, sizeof r));
	CHECK(s2mps14_rtc_decode(r, MODEL24, &secs, &year) && secs == 1797695850 && year == 2026);

	CHECK(!decode(0x10, 0x11, 0x12, 0x10, 0x12, 0x26, BCD | MODEL24, &secs, &year));
	CHECK(decode(0, 5, 12, 29, 2, 24, MODEL24, &secs, &year) && secs == 1709208300);

	CHECK(decode(0, 0, 0, 1, 1, 13, MODEL24, &secs, &year) && secs == 1356998400 &&
	      year == S2MPS14_RTC_UNSET_YEAR);
	CHECK(!decode(0, 0, 0, 1, 13, 26, MODEL24, &secs, &year));
	CHECK(!decode(0, 0, 0, 29, 2, 25, MODEL24, &secs, &year));
	CHECK(!decode(0, 0, 0, 0, 1, 26, MODEL24, &secs, &year));
	CHECK(!decode(60, 0, 0, 1, 1, 26, MODEL24, &secs, &year));
	CHECK(!decode(0, 0, 24, 1, 1, 26, MODEL24, &secs, &year));
	CHECK(!decode(0x5a, 0, 0, 1, 1, 0x26, BCD | MODEL24, &secs, &year));

	s2mps14_rtc_encode(1709165100 - 600, r);
	CHECK(r[2] == 23 + 0x40 && r[4] == 28 && r[5] == 2 && r[6] == 24);
}

int main(void)
{
	rtc();
	if (failures)
		printf("rinato_test: %d failures\n", failures);
	return failures != 0;
}
