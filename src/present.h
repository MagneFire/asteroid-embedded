#ifndef PRESENT_H
#define PRESENT_H
#include <stdint.h>
#include <stdbool.h>

struct app_caps;

void present_init(const struct app_caps *caps);
void present_calc(void);
void present_game(void);
void present_agenda(void);
void present_agenda_day(uint32_t date);
void present_activity(void);
void present_workout(void);
void present_heart_log(void);
void present_settings(void);
void present_media(void);
void present_events(uint32_t now);
void present_weather(void);
void present_clock(uint32_t now);
void present_clock_soon(void);
uint32_t present_clock_get_next_ms(uint32_t now);
#endif
