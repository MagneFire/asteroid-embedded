#ifndef HRLOG_H
#define HRLOG_H
#include <stdint.h>
#include <stdbool.h>

#define HRLOG_SAMPLES   144
#define HRLOG_TIMEOUT_S 120
/* A sensor that finds no skin for this long gives up early. */
#define HRLOG_NO_CONTACT_S 10

void hrlog_init(void);
/* Every interval_min minutes of the clock (rtc), 0 for never: whether
 * the sensor has to be on for a reading, timed on now_ms. steady_bpm is
 * the rate once it can be kept, else 0; contact is hub_get_heart_contact's.
 * *no_contact, where given, is set when this call gave up for lack of
 * skin. */
bool hrlog_poll(uint32_t now_ms, uint32_t rtc, unsigned interval_min, uint32_t steady_bpm,
		int contact, bool *no_contact);
uint32_t hrlog_get_next_ms(uint32_t now_ms, uint32_t rtc, unsigned interval_min);
/* The readings from `since` on, oldest first: their times (RTC) and rates. */
unsigned hrlog_get(uint32_t since, uint32_t *times, uint8_t *bpm, unsigned max);
/* Readings taken elsewhere, oldest first, saved once. */
void hrlog_add(const uint32_t *times, const uint8_t *bpm, unsigned count);
/* The time of the newest reading, 0 if none. */
uint32_t hrlog_get_last(void);
#endif
