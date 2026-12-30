/* The BG firmware's own parts and what they share. */
#ifndef BG_H
#define BG_H
#include <stdbool.h>
#include <stdint.h>
#include "sensors/bg_proto.h"

#define VERSION_NAME "hoki-mcu"

struct bg_wants {
	bool enabled[BG_SENSORS];
	uint16_t period_ms[BG_SENSORS];
	bool asleep;
};

extern struct bg_wants wants;

/* -EBUSY without room for it now, to be tried again. */
int bg_send_event(enum bg_type type, const void *payload, uint16_t length)
	__attribute__((warn_unused_result));

void motion_init(void);
bool motion_has_compass(void);
/* After any change of the wants. */
void motion_update(void);
void motion_poll(uint32_t now);

/* The log's oldest text, not taken from it. */
unsigned log_peek(char *text, unsigned size);
void log_drop(unsigned count);
#endif
