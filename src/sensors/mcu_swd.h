/* beluga's Apollo3 over SWD from the console. */
#ifndef MCU_SWD_H
#define MCU_SWD_H
#include "asteroid.h"

#define MCU_USAGE                                                                            \
	"probe | status | khz [n] | backup | flash [file] | restore [file] | ramrun <addr> " \
	"[file] | log [-f] | shell | reset | peek <addr> [bytes] | regs | nor [offset] [bytes]"

bool mcu_swd_available(void);
void mcu_command(const char *args, say_fn say);
/* The MCU's state into /mcu-crash-0.txt or -1.txt before a reset, and
 * a line into the log; false if SWD is busy or does not reach it. */
bool mcu_save_blackbox(const char *why);
/* After each start of our firmware: has it wait for us after a fault. */
void mcu_watch(void);
/* Whenever the MCU may run something else or not wait: stock firmware,
 * a reset, SWD, a power off. */
void mcu_unwatch(void);
/* On a bad header from the MCU: whether it faulted, read and let go of
 * if so. */
bool mcu_fault_check(void);
#endif
