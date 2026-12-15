/* Our Apollo3 firmware's console and log, read and written over SWD
 * while its core runs (src/soc/apollo3/swdbox.c is the other side). */
#ifndef SWD_BOX_H
#define SWD_BOX_H
#include "swd.h"

#define SWD_BOX_MAGIC    0x58425753u
#define SWD_BOX_IN_SIZE  256u
#define SWD_BOX_OUT_SIZE 1728u
#define SWD_LOG_RECORD   0x400u
#define SWD_LOG_SIG      0x43474244u
/* The largest log zone a firmware has had, header included. */
#define SWD_LOG_MAX 0x10000u

/* Words in the box's reserved part: the AP sets AP_WATCH to WATCHING
 * to have the firmware wait after a fault, which counts FAULT_SEQ up,
 * until the AP copies it to FAULT_ACK. */
#define SWD_BOX_AP_WATCH  48u
#define SWD_BOX_FAULT_SEQ 52u
#define SWD_BOX_FAULT_ACK 56u
#define SWD_BOX_WATCHING  0x54575041u /* "APWT" */

typedef void (*swd_sink)(const char *s, size_t n, void *ctx);

struct swd_box {
	uint32_t magic;
	uint32_t in_head, in_tail, out_head, out_tail;
	uint32_t log_base, log_console;
};

/* Reads and checks the box: NULL, or why it is not usable. Nothing in
 * it is taken as an address unless its sizes are the ones known here. */
const char *swd_box_read(const struct swd_link *l, struct swd_box *b);
/* The console log, or with record the fault record after it, to sink.
 * buf holds SWD_LOG_MAX bytes. */
const char *swd_box_log(const struct swd_link *l, const struct swd_box *b, bool record,
			uint32_t *buf, swd_sink sink, void *ctx);
/* One byte into the firmware's input: 1 while its ring is full. */
int swd_box_put(const struct swd_link *l, uint8_t c);
/* The firmware's output so far to sink. */
int swd_box_drain(const struct swd_link *l, swd_sink sink, void *ctx);
/* The firmware has a terminal attached while this is set. */
int swd_box_attach(const struct swd_link *l, bool on);
#endif
