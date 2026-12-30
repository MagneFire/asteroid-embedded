/* The SDA429W's display hardware at rest between frames. */
#ifndef MDSS_REST_H
#define MDSS_REST_H
#include "asteroid.h"

enum mdss_rest_stage {
	MDSS_REST_OFF,
	MDSS_REST_CLOCKS, /* the DSI PLL and the link clocks off */
	MDSS_REST_GDSC,   /* and the MDSS clocks and power domain */
};

/* How far mdss_rest_enter goes: all the way, or only to the clocks once the
 * PHY has not read back. */
enum mdss_rest_stage mdss_rest_get_stage(void);
/* Rests with the last frame sent, on the pipe at pipe_base with its flush
 * bit; false if the hardware stays on. */
bool mdss_rest_enter(uint32_t pipe_base, uint32_t pipe_flush);
/* Whether the power domain is off, which mdss_rest_enter does not promise. */
bool mdss_rest_is_collapsed(void);
void mdss_rest_leave(void);

#endif
