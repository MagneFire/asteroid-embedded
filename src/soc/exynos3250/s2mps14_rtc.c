#include "asteroid.h"
#include "civil.h"
#include "s2mps14_rtc.h"

#define HOUR_PM BIT(6)

bool s2mps14_rtc_decode(const uint8_t r[S2MPS14_RTC_N], uint8_t ctrl, uint32_t *secs,
			uint32_t *year)
{
	if (ctrl & S2MPS14_RTC_CTRL_BCD)
		return false;
	struct civil c = {
		.second = r[0] & 0x7f,
		.minute = r[1] & 0x7f,
		.hour = r[2] & 0x1f,
		.day = r[4] & 0x3f,
		.month = r[5] & 0x1f,
		.year = S2MPS14_RTC_BASE_YEAR + (r[6] & 0x7f),
	};
	static const uint8_t mdays[12] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	if (c.second > 59 || c.minute > 59 || c.hour > 23 || c.month < 1 || c.month > 12 ||
	    c.day < 1 || c.day > mdays[c.month - 1] || (c.month == 2 && c.day == 29 && c.year % 4))
		return false;
	*secs = epoch_from_civil(&c);
	*year = c.year;
	return true;
}

void s2mps14_rtc_encode(uint32_t secs, uint8_t r[S2MPS14_RTC_N])
{
	struct civil c;
	civil_from_epoch(secs, &c);
	r[0] = (uint8_t)c.second;
	r[1] = (uint8_t)c.minute;
	r[2] = (uint8_t)(c.hour | (c.hour >= 12 ? HOUR_PM : 0));
	r[3] = (uint8_t)BIT(c.weekday);
	r[4] = (uint8_t)c.day;
	r[5] = (uint8_t)c.month;
	r[6] = (uint8_t)(c.year - S2MPS14_RTC_BASE_YEAR);
}

void s2mps14_rtc_alarm(uint32_t secs, bool on, uint8_t regs[S2MPS14_RTC_N])
{
	s2mps14_rtc_encode(secs, regs);
	regs[3] = 0;
	for (unsigned i = 0; on && i < S2MPS14_RTC_N; i++)
		if (i != 3)
			regs[i] |= S2MPS14_RTC_ALARM_ON;
}
