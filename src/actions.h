#ifndef ACTIONS_H
#define ACTIONS_H
#include <stdbool.h>
#include <stdint.h>

/* Does nothing while the AP has the panel. */
void action_bluetooth_start(void);
/* From the main loop later, as NimBLE cannot be stopped from its own
 * callbacks. Waits longer each time until the radio keeps running. */
void action_bluetooth_restart(void);
/* For when Bluetooth is started or stopped by hand. */
void action_bluetooth_cancel_restart(void);
/* The MCU's radio is off while the AP has the panel, as its own
 * Bluetooth serves the phone then; taken back, it starts again if the
 * setting has it on. */
void action_bluetooth_lend(bool to_ap, uint32_t now);
/* The same on a shelf, off the wrist for hours. */
void action_bluetooth_off_wrist(bool down, uint32_t now);
void action_setting_toggled(int setting);
void action_set_clock(int kind, int value);
void action_setting_value(int setting, int value);
int action_reset_watch(void);
#endif
