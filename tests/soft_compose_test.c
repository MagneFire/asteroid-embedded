/* The drawing calls of a SoC without a GPU driver (soft_compose.c) go to
 * the CPU's drawing. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "asteroid.h"
#include "gpu/a3xx.h"
#include "gpu/soft.h"

#define W 16
#define H 8

uintptr_t gpu_host_base;
#define ADDR_OF(p) ((uint32_t)((uintptr_t)(p) - gpu_host_base))

void rotation_buffer(uint32_t *buf, uint32_t stride)
{
}

void log_printf(const char *fmt, ...)
{
}

static uint32_t frame[H * W], layer[H * W];

static void check(bool ok, const char *what)
{
	if (!ok) {
		printf("soft_compose_test: %s\n", what);
		exit(1);
	}
}

int main(void)
{
	gpu_host_base = (uintptr_t)&frame < (uintptr_t)&layer ? (uintptr_t)&frame :
								(uintptr_t)&layer;
	check(gpu_init() && gpu_selftest(), "start");
	check(!gpu_ready() && !gpu_draw_untouched(), "no GPU");
	uint32_t size;
	uint8_t *pool = soft_pool(&size), *p = gpu_alloc(16, 16);
	check(p >= pool && p < pool + size, "memory is the CPU's");

	const int32_t clip[4] = { 0, 0, W, H };
	check(paint_begin(layer, W, H, W), "paint_begin");
	paint_rect(0, 0, 4, 4, clip, 0xff0000ffu, true);
	paint_end();
	paint_finish();
	check(layer[0] == 0xff0000ffu && !layer[W * 4], "the layer is painted");

	struct gpu_target t = { ADDR_OF(frame), W, H, W * 4, false };
	gpu_draw_begin(&t);
	gpu_draw_layer(ADDR_OF(layer), W, H, W * 4);
	check(gpu_draw_end(), "draw");
	check((frame[0] & 0xffffff) == 0xff0000 && !(frame[W * 4] & 0xffffff),
	      "the layer is drawn");

	printf("soft_compose_test: ok\n");
	return 0;
}
