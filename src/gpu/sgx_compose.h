/* The frame put together on the SGX530 (sgx_compose.c): the drawing
 * calls of draw.h and a3xx.h on minnow, each frame on the GPU while it
 * is on and works, otherwise on the CPU (soft.c). */
#ifndef SGX_COMPOSE_H
#define SGX_COMPOSE_H
#include <stdint.h>
#include <stdbool.h>

/* Composites on the GPU from the next frame, starting it, or on the CPU
 * with the GPU off; false if the GPU cannot be used. */
bool sgx_compose_set_enabled(bool enabled);
bool sgx_compose_is_enabled(void);
/* With overlap on, gpu_draw_end only starts the frame's render, and
 * sgx_compose_settle waits for it before the frame is shown, drawing it
 * on the CPU if the GPU failed; false if the frame is lost. */
void sgx_compose_overlap_set_enabled(bool enabled);
bool sgx_compose_overlap_is_enabled(void);
bool sgx_compose_settle(void);

/* Memory the addresses the drawing calls are given lie in, which the GPU
 * maps: on the watch the frame buffers, the layers and soft_alloc's
 * pool; a host test sets its own. */
struct sgx_region {
	uint32_t addr, size;
};

void sgx_compose_regions(const struct sgx_region *regions, unsigned count);
#endif
