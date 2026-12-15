/* beluga-ap's Apollo3 over SWD from the console. */
#ifndef MCU_SWD_H
#define MCU_SWD_H
#include "asteroid.h"

#define MCU_USAGE                                                                            \
	"probe | status | khz [n] | backup | flash [file] | restore [file] | ramrun <addr> " \
	"[file] | log [-f] | shell | reset | peek <addr> [bytes] | regs"

bool mcu_swd_available(void);
void mcu_command(const char *args, say_fn say);
#endif
