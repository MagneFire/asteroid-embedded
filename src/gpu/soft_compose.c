/* draw.h, a3xx.h and paint.h for a SoC without a GPU driver, all on the CPU. */
#include "gpu/a3xx.h"
#include "gpu/soft.h"

bool gpu_init(void)
{
	return soft_init();
}

bool gpu_selftest(void)
{
	return soft_selftest();
}

void gpu_suspend(void)
{
	soft_suspend();
}

bool gpu_reads_layers(void)
{
	return false;
}

bool gpu_ready(void)
{
	return false;
}

bool gpu_draw_untouched(void)
{
	return false;
}

void *gpu_alloc(uint32_t size, uint32_t align)
{
	return soft_alloc(size, align);
}

void gpu_draw_begin(const struct gpu_target *t)
{
	soft_draw_begin(t);
}

bool gpu_draw_program(struct gpu_shader *vs, struct gpu_shader *fs)
{
	return soft_draw_program(vs, fs);
}

void gpu_draw_consts(int stage, unsigned first_vec4, const float *v, unsigned nvec4)
{
}

void gpu_draw_texture(int unit, uint32_t addr, uint32_t width, uint32_t height,
		      uint32_t pitch_bytes)
{
}

void gpu_draw_texture_format(int unit, uint32_t addr, uint32_t width, uint32_t height,
			     uint32_t pitch_bytes, enum gpu_tex format)
{
}

void gpu_draw_invalidate_textures(void)
{
	soft_draw_invalidate_textures();
}

void gpu_draw_blend(bool premultiplied_over)
{
	soft_draw_blend(premultiplied_over);
}

void gpu_draw_triangles(uint32_t vbo_addr, unsigned stride, unsigned nattrs,
			const uint8_t *attr_ncomp, unsigned nverts)
{
	soft_draw_triangles(vbo_addr, stride, nattrs, attr_ncomp, nverts);
}

void gpu_draw_layer(uint32_t tex_addr, uint32_t width, uint32_t height, uint32_t pitch_bytes)
{
	soft_draw_layer(tex_addr, width, height, pitch_bytes);
}

void gpu_draw_layer_at(uint32_t tex_addr, uint32_t width, uint32_t height, uint32_t pitch_bytes,
		       int x, int y, float alpha)
{
	soft_draw_layer_at(tex_addr, width, height, pitch_bytes, x, y, alpha);
}

void gpu_draw_layer_parts(uint32_t tex_addr, uint32_t width, uint32_t height, uint32_t pitch_bytes,
			  int x, int y, float alpha, const struct gpu_rect *parts, unsigned n)
{
	soft_draw_layer_parts(tex_addr, width, height, pitch_bytes, x, y, alpha, parts, n);
}

void gpu_draw_layer_round(uint32_t tex_addr, uint32_t width, uint32_t height, uint32_t pitch_bytes,
			  int x, int y, float alpha)
{
	soft_draw_layer_round(tex_addr, width, height, pitch_bytes, x, y, alpha);
}

void gpu_draw_turn(float c, float s)
{
	soft_draw_turn(c, s);
}

void gpu_draw_turn_vertices(float *v, unsigned n, unsigned stride)
{
	soft_draw_turn_vertices(v, n, stride);
}

void gpu_draw_cpu_sync(void *buf, uint32_t bytes)
{
	soft_draw_cpu_sync(buf, bytes);
}

void gpu_draw_submit(void)
{
	soft_draw_submit();
}

bool gpu_draw_wait(void)
{
	return soft_draw_wait();
}

bool gpu_draw_end(void)
{
	return soft_draw_end();
}

void paint_rounded_clip(const float *clip)
{
	soft_paint_rounded_clip(clip);
}

bool paint_begin(uint32_t *layer, uint32_t width, uint32_t height, uint32_t stride_px)
{
	return soft_paint_begin(layer, width, height, stride_px);
}

void paint_rect(float x0, float y0, float x1, float y1, const int32_t clip[4], uint32_t color,
		bool copy)
{
	soft_paint_rect(x0, y0, x1, y1, clip, color, copy);
}

bool paint_texture(const uint8_t *data, uint32_t stride, uint32_t width, uint32_t height,
		   int format, int dx, int dy, int dw, int dh, const int32_t clip[4], uint32_t tint,
		   bool colorize)
{
	return soft_paint_texture(data, stride, width, height, format, dx, dy, dw, dh, clip, tint,
				  colorize);
}

bool paint_rounded(float x0, float y0, float x1, float y1, const float radii[4], float border,
		   const int32_t clip[4], uint32_t fill, uint32_t edge)
{
	return soft_paint_rounded(x0, y0, x1, y1, radii, border, clip, fill, edge);
}

void paint_cpu(uint32_t y0, uint32_t y1)
{
	soft_paint_cpu(y0, y1);
}

void paint_sync(void)
{
	soft_paint_sync();
}

void paint_end(void)
{
	soft_paint_end();
}

void paint_finish(void)
{
	soft_paint_finish();
}

void paint_log(void)
{
}

bool paint_overlap_is_enabled(void)
{
	return false;
}

void paint_wait(void)
{
}

bool paint_bounds(const uint32_t *layer, struct paint_bounds *b)
{
	return false;
}
