#ifndef NOTIFY_H
#define NOTIFY_H
#include <stdint.h>

#define NOTIFY_MAX 20
#define SNOOZE_MAX 5

struct notification {
	int32_t id;
	uint32_t time, seq;
	char package[48], app[32], icon[32], vibrate[12];
	char summary[96], body[384];
};

void notify_feed(const uint8_t *data, unsigned len);
unsigned notify_get_count(void);
const struct notification *notify_get(unsigned i);
void notify_dismiss(int32_t id);
void notify_dismiss_all(void);
void notify_snooze(int32_t id, uint32_t until);
void notify_tick(uint32_t now);
uint32_t notify_get_serial(void);
#endif
