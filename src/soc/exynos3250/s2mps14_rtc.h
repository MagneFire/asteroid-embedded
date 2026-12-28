#ifndef S2MPS14_RTC_H
#define S2MPS14_RTC_H
#include <stdbool.h>
#include <stdint.h>

#define S2MPS14_RTC_CTRL_BCD     0x01
#define S2MPS14_RTC_CTRL_MODEL24 0x02
#define S2MPS14_RTC_N            7
#define S2MPS14_RTC_BASE_YEAR    2000
#define S2MPS14_RTC_UNSET_YEAR   2013

/* The hour is wrong in 12 hour mode, which rtc_is_valid refuses. */
bool s2mps14_rtc_decode(const uint8_t regs[S2MPS14_RTC_N], uint8_t ctrl, uint32_t *secs,
			uint32_t *year);
/* The PM bit is set past noon, as the chip itself does. */
void s2mps14_rtc_encode(uint32_t secs, uint8_t regs[S2MPS14_RTC_N]);
#define S2MPS14_RTC_ALARM_ON 0x80
void s2mps14_rtc_alarm(uint32_t secs, bool on, uint8_t regs[S2MPS14_RTC_N]);
#endif
