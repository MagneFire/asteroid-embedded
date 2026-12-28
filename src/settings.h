#ifndef SETTINGS_H
#define SETTINGS_H
#include <stdint.h>
#include "ui/codes.h"

/* The daily step goal is set in units of STEP_GOAL_UNIT steps. */
#define STEP_GOAL_UNIT 500
#define STEP_GOAL_MAX  40

int setting_get(enum setting setting);
void setting_set(enum setting setting, int value);
void settings_flush(void);        /* write changed settings to the store now */
void settings_save(void);         /* the same, but a failing store gets a rest */
void settings_forget(void);       /* drop the changes not written yet */
void settings_poll(uint32_t now); /* write them once they have been quiet for a while */
const char *setting_get_name(enum setting setting);
void settings_changed(void);
#endif
