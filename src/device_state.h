/* What the device is doing, for the drivers that act on it. */
#ifndef DEVICE_STATE_H
#define DEVICE_STATE_H
#include <stdint.h>
#include <stdbool.h>

enum device_screen {
	DEVICE_SCREEN_OFF,
	DEVICE_SCREEN_AMBIENT, /* always-on face */
	DEVICE_SCREEN_LIT,     /* white or red behind the hub's display or the hands */
	DEVICE_SCREEN_ON
};

struct device_state {
	bool awake;
	uint8_t screen; /* enum device_screen */
	uint8_t wrist;  /* enum off_wrist_state */
	bool lent;      /* the AP has the panel */
};

struct device_state device_get_state(void);
#endif
