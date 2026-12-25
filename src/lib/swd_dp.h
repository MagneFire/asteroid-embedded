/* Serial Wire Debug from two pins the caller drives: the SW-DP and the
 * MEM-AP behind it, as the memory reads and writes swd.c is built on. */
#ifndef SWD_DP_H
#define SWD_DP_H
#include "swd.h"

/* out and in clock count bits (up to 32) LSB first, SWCLK low between bits;
 * drive turns the SWDIO output on or hands the line to the target.
 * sleep_us also keeps the caller's own work going (a watchdog, USB),
 * and is called with 0 between the parts of a long block. */
struct swd_pins {
	void (*out)(void *ctx, uint32_t bits, unsigned count);
	uint32_t (*in)(void *ctx, unsigned count);
	void (*drive)(void *ctx, bool on);
	uint32_t (*now_us)(void *ctx);
	void (*sleep_us)(void *ctx, uint32_t us);
	void *ctx;
};

#define SWD_DP_WAIT    -2 /* the target kept answering WAIT */
#define SWD_DP_FAULT   -3 /* a sticky error, cleared again */
#define SWD_DP_LINK    -1 /* no answer or a bad one */
#define SWD_DP_ALIGN   -4 /* an address not at a word */
#define SWD_DP_WAIT_US 10000000u

struct swd_dp {
	const struct swd_pins *pins;
	/* How long one call may keep retrying WAIT answers. */
	uint32_t wait_us;
	uint32_t dpidr;
	uint32_t waits, faults, errors;
	/* Private: the link is up, needs a line reset, and the cache of
	 * SELECT and CSW. */
	bool up, resync;
	uint32_t select, csw, start_us;
};

/* A line reset, the DP powered up and the MEM-AP set for word accesses
 * with the address incremented. */
int swd_dp_connect(struct swd_dp *debug_port, const struct swd_pins *pins);
/* Drops the power requests, after a line reset if the line was lost,
 * and leaves the line idle. */
void swd_dp_disconnect(struct swd_dp *debug_port);
int swd_dp_read(struct swd_dp *debug_port, uint32_t addr, uint32_t *value);
int swd_dp_write(struct swd_dp *debug_port, uint32_t addr, uint32_t value);
int swd_dp_read_block(struct swd_dp *debug_port, uint32_t addr, uint32_t *buf, uint32_t words);
int swd_dp_write_block(struct swd_dp *debug_port, uint32_t addr, const uint32_t *buf,
		       uint32_t words);
/* A link for swd.c over debug_port. */
void swd_dp_link(struct swd_dp *debug_port, struct swd_link *link);
#endif
