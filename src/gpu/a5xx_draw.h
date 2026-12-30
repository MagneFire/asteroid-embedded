/* The Adreno 504's side of draw.c. Addresses are the CPU's. */
#ifndef A5XX_DRAW_H
#define A5XX_DRAW_H
#include "gpu/draw.h"

void a5xx_draw_start(void);
void a5xx_draw_begin(const struct gpu_target *target);
bool a5xx_draw_program(enum gpu_shader_id vs_id, enum gpu_shader_id fs_id);
void a5xx_draw_consts(int stage, const float *values, unsigned nvec4);
void a5xx_draw_texture(uint32_t addr, uint32_t width, uint32_t height, uint32_t pitch_bytes,
		       enum gpu_tex format);
void a5xx_draw_invalidate_textures(void);
void a5xx_draw_blend(bool premultiplied_over);
void a5xx_draw_triangles(uint32_t vbo_addr, unsigned stride, unsigned nattrs,
			 const uint8_t *attr_ncomp, unsigned nverts);
void a5xx_draw_submit(void);
bool a5xx_draw_wait(void);
#endif
