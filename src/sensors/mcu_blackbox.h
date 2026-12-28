/* What beluga's Apollo3 was doing when it stopped answering or faulted,
 * read over SWD before the AP resets it: its registers, fault status,
 * with our firmware the fault record and the end of its log, then the
 * stack, as text for a RAM file. What is read last is what a link too
 * slow for the deadline loses. */
#ifndef MCU_BLACKBOX_H
#define MCU_BLACKBOX_H
#include "lib/swd.h"

#define MCU_BB_STACK    1024u
#define MCU_BB_LOG_TAIL 2048u
#define MCU_BB_TEXT_MAX 16384u
/* The whole capture, after which what is left is not read. */
#define MCU_BB_DEADLINE_US 400000u

/* Up to MCU_BB_STACK bytes from sp, inside SRAM only: their count, 0
 * for an sp outside it. */
uint32_t mcu_bb_stack(uint32_t sp, uint32_t *from);
/* The file for capture seq, two of them in turn. */
const char *mcu_bb_name(uint32_t seq);
/* Halts the core and reads it into text, with a line for the log in
 * line: the text's length, or < 0 if the core would not halt. The core
 * is left halted. */
int mcu_bb_capture(const struct swd_link *link, const char *why, uint32_t seq, char *text,
		   unsigned cap, char *line, unsigned line_cap);
#endif
