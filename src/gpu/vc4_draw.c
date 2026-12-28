/* Frames drawn by the V3D from a bin list and a render list. The vertices are given already
 * shaded and in pixels (NV shader state), so the binner needs no vertex shader. */
#include "asteroid.h"
#include "gpu/vc4.h"
#include "gpu/vc4_draw.h"
#include "gpu/vc4_shaders.h"

#define FRAME_MS 100

/* The binner initialises the tile state itself and gives every tile a first block of
 * VC4_TILE_BLOCK_BYTES, then blocks of 128 as its list grows. */
#define BIN_FLAGS        0x44u
#define TILE_STATE_BYTES 48u
/* Triangles with 16-bit indices: the format the binner's array primitives write. */
#define PRIMITIVE_LIST_TRIANGLES 0x12u
/* Front and back faces, the depth test always passing and nothing written to depth. */
#define CONFIG_FACES      0x03u
#define CONFIG_DEPTH_FUNC 0x70u
#define CONFIG_EARLY_Z    0x00u
#define MODE_TRIANGLES    4u

#define NV_SINGLE_THREAD 0x01u
#define NV_RECORD_BYTES  16u
/* x and y in 12.4 fixed point, then z and 1/Wc as floats, then the varyings. */
#define VERTEX_HEADER_BYTES 12u
#define COLOR_VARYINGS      4u
#define TEX_VARYINGS        2u
#define TEX_UNIFORMS        3u
#define COLOR_VERTEX_BYTES  (VERTEX_HEADER_BYTES + COLOR_VARYINGS * 4)
#define TEX_VERTEX_BYTES    (VERTEX_HEADER_BYTES + TEX_VARYINGS * 4)
#define CLEAR_BLACK         0xff000000u

/* Texture parameters P0 and P1 of a raster RGBA32R texture, sampled nearest and clamped. Its
 * type's top bit is in P1, its other bits (all 0) in P0. */
#define TEX_P0_ADDR_MASK 0xfffff000u
#define TEX_P1_RGBA32R   BIT(31)
#define TEX_P1_NEAREST   (BIT(7) | BIT(4))
#define TEX_P1_CLAMP     (BIT(2) | BIT(0))
#define TEX_MAX          2048u

#define BCL_END     (VC4_BCL_OFF + VC4_BCL_SIZE)
#define RECORD_END  (VC4_RECORD_OFF + VC4_RECORD_SIZE)
#define UNIFORM_END (VC4_UNIFORM_OFF + VC4_UNIFORM_SIZE)
#define VERTEX_END  (VC4_VERTEX_OFF + VC4_VERTEX_SIZE)
/* What the bin list ends with. */
#define BCL_TAIL 2u

enum {
	FS_COLOR,
	FS_COLOR_BLEND,
	FS_TEX,
	FS_TEX_BLEND,
	FS_COUNT
};

static const struct {
	const uint64_t *code;
	uint32_t count;
} shaders[FS_COUNT] = {
	{ vc4_fs_color, ARRAY_SIZE(vc4_fs_color) },
	{ vc4_fs_color_blend, ARRAY_SIZE(vc4_fs_color_blend) },
	{ vc4_fs_tex_alpha, ARRAY_SIZE(vc4_fs_tex_alpha) },
	{ vc4_fs_tex_alpha_blend, ARRAY_SIZE(vc4_fs_tex_alpha_blend) },
};

static uint32_t shader_pa[FS_COUNT];
static bool loaded;

/* The frame being built: where the next of each goes, as offsets from GPU_BASE. */
static struct {
	uint32_t bcl, record, uniform, vertex;
	uint32_t target, width, height;
	bool refused;
} frame = { .refused = true };

static unsigned refusals;

static void refuse(const char *why)
{
	if (!frame.refused && !refusals++)
		log_printf("v3d: frame refused: %s\n", why);
	frame.refused = true;
}

/* n bytes from *at, aligned, below end; the frame is refused when they do not fit. */
static bool take(uint32_t *at, uint32_t end, uint32_t n, uint32_t align, uint32_t *off)
{
	uint32_t p = (*at + align - 1) & ~(align - 1);
	if (frame.refused)
		return false;
	if (p > end || n > end - p) {
		refuse("lists full");
		return false;
	}
	*at = p + n;
	*off = p;
	return true;
}

static uint32_t float_bits(float f)
{
	union {
		float f;
		uint32_t u;
	} v = { .f = f };

	return v.u;
}

/* A pixel position in 12.4 fixed point, rounded, the farthest that fits standing in for what
 * does not. */
static int16_t fixed_12_4(float px)
{
	float v = px * 16.0f;
	if (v != v)
		return 0;
	if (v <= -32768.0f)
		return -32768;
	if (v >= 32767.0f)
		return 32767;
	return (int16_t)(v < 0.0f ? v - 0.5f : v + 0.5f);
}

/* The vertex header, written a word at a time to the uncached memory. */
static uint32_t *put_position(uint32_t *v, float x, float y)
{
	*v++ = (uint16_t)fixed_12_4(x) | (uint32_t)(uint16_t)fixed_12_4(y) << 16;
	*v++ = float_bits(0.0f);
	*v++ = float_bits(1.0f);
	return v;
}

void vc4_draw_init(void)
{
	uint32_t at = VC4_QPU_OFF;
	for (unsigned i = 0; i < FS_COUNT; i++) {
		volatile uint32_t *dst = vc4_ptr(at);
		for (uint32_t k = 0; k < shaders[i].count; k++) {
			dst[2 * k] = (uint32_t)shaders[i].code[k];
			dst[2 * k + 1] = (uint32_t)(shaders[i].code[k] >> 32);
		}
		shader_pa[i] = vc4_pa(at);
		at += shaders[i].count * 8;
	}
	loaded = true;
}

void vc4_draw_begin(const struct gpu_target *t)
{
	uint32_t off;

	frame.bcl = VC4_BCL_OFF;
	frame.record = VC4_RECORD_OFF;
	frame.uniform = VC4_UNIFORM_OFF;
	frame.vertex = VC4_VERTEX_OFF;
	frame.target = t->base;
	frame.width = t->width;
	frame.height = t->height;
	frame.refused = false;
	if (!loaded) {
		refuse("no shaders");
		return;
	}
	if (!t->width || !t->height || t->width > TEX_MAX || t->height > TEX_MAX ||
	    (t->width & 3) || t->rgba || t->pitch_bytes != t->width * 4 || (t->base & 15)) {
		refuse("target layout");
		return;
	}
	uint32_t tiles_x = (t->width + VC4_TILE_PIXELS - 1) / VC4_TILE_PIXELS;
	uint32_t tiles_y = (t->height + VC4_TILE_PIXELS - 1) / VC4_TILE_PIXELS;
	if (tiles_x * tiles_y * TILE_STATE_BYTES > VC4_TSDA_SIZE) {
		refuse("target too big");
		return;
	}
	if (!take(&frame.bcl, BCL_END - BCL_TAIL, 37, 1, &off))
		return;

	uint8_t *p = vc4_ptr(off);
	vc4_put8(&p, VC4_PACKET_TILE_BINNING_MODE_CONFIG);
	vc4_put32(&p, vc4_pa(VC4_TILE_ALLOC_OFF));
	vc4_put32(&p, VC4_TILE_ALLOC_SIZE);
	vc4_put32(&p, vc4_pa(VC4_TSDA_OFF));
	vc4_put8(&p, tiles_x);
	vc4_put8(&p, tiles_y);
	vc4_put8(&p, BIN_FLAGS);
	vc4_put8(&p, VC4_PACKET_START_TILE_BINNING);
	vc4_put8(&p, VC4_PACKET_PRIMITIVE_LIST_FORMAT);
	vc4_put8(&p, PRIMITIVE_LIST_TRIANGLES);
	vc4_put8(&p, VC4_PACKET_CLIP_WINDOW);
	vc4_put16(&p, 0);
	vc4_put16(&p, 0);
	vc4_put16(&p, t->width);
	vc4_put16(&p, t->height);
	vc4_put8(&p, VC4_PACKET_VIEWPORT_OFFSET);
	vc4_put16(&p, 0);
	vc4_put16(&p, 0);
	vc4_put8(&p, VC4_PACKET_CONFIGURATION_BITS);
	vc4_put8(&p, CONFIG_FACES);
	vc4_put8(&p, CONFIG_DEPTH_FUNC);
	vc4_put8(&p, CONFIG_EARLY_Z);
}

/* The shader state record for count vertices at vertices_off and the bin list's draw of them
 * as triangles. */
static bool emit_draw(unsigned shader, uint32_t stride, uint32_t varyings, uint32_t uniforms,
		      uint32_t uniforms_off, uint32_t vertices_off, uint32_t count)
{
	uint32_t record, cl;
	if (!take(&frame.record, RECORD_END, NV_RECORD_BYTES, 16, &record) ||
	    !take(&frame.bcl, BCL_END - BCL_TAIL, 15, 1, &cl))
		return false;

	volatile uint32_t *r = vc4_ptr(record);
	r[0] = NV_SINGLE_THREAD | stride << 8 | uniforms << 16 | varyings << 24;
	r[1] = shader_pa[shader];
	r[2] = vc4_pa(uniforms_off);
	r[3] = vc4_pa(vertices_off);

	uint8_t *p = vc4_ptr(cl);
	vc4_put8(&p, VC4_PACKET_NV_SHADER_STATE);
	vc4_put32(&p, vc4_pa(record));
	vc4_put8(&p, VC4_PACKET_GL_ARRAY_PRIMITIVE);
	vc4_put8(&p, MODE_TRIANGLES);
	vc4_put32(&p, count);
	vc4_put32(&p, 0);
	return true;
}

bool vc4_draw_triangles(const float *vbo, unsigned stride_floats, unsigned nverts, bool blend)
{
	unsigned n = nverts / 3 * 3;
	uint32_t off;

	if (frame.refused)
		return false;
	if (stride_floats < 8) {
		refuse("vertex layout");
		return false;
	}
	if (!n)
		return true;
	if (n > (VERTEX_END - frame.vertex) / COLOR_VERTEX_BYTES ||
	    !take(&frame.vertex, VERTEX_END, n * COLOR_VERTEX_BYTES, 16, &off)) {
		refuse("out of room");
		return false;
	}

	/* soft_draw_triangles' pixels: y up in clip space, row 0 at the top. */
	float w = (float)frame.width * 0.5f, h = (float)frame.height * 0.5f;
	uint32_t *v = vc4_ptr(off);
	for (unsigned i = 0; i < n; i += 3) {
		const float *c = vbo + i * stride_floats + 4;
		for (unsigned k = i; k < i + 3; k++) {
			const float *f = vbo + k * stride_floats;
			v = put_position(v, (f[0] + 1.0f) * w, (1.0f - f[1]) * h);
			for (unsigned j = 0; j < COLOR_VARYINGS; j++)
				*v++ = float_bits(c[j]);
		}
	}
	return emit_draw(blend ? FS_COLOR_BLEND : FS_COLOR, COLOR_VERTEX_BYTES, COLOR_VARYINGS, 0,
			 VC4_UNIFORM_OFF, off, n);
}

/* A part of the texture clipped to it as soft_draw_layer_parts clips it; false if nothing is
 * left. */
static bool clip_part(const struct gpu_rect *r, uint32_t w, uint32_t h, int *x0, int *y0, int *x1,
		      int *y1)
{
	int64_t rx0 = r->x < 0 ? 0 : r->x;
	int64_t ry0 = r->y < 0 ? 0 : r->y;
	int64_t rx1 = (int64_t)r->x + (int64_t)r->width;
	int64_t ry1 = (int64_t)r->y + (int64_t)r->height;
	if (rx1 > (int64_t)w)
		rx1 = (int64_t)w;
	if (ry1 > (int64_t)h)
		ry1 = (int64_t)h;
	*x0 = (int)rx0;
	*y0 = (int)ry0;
	*x1 = (int)rx1;
	*y1 = (int)ry1;
	return rx0 < rx1 && ry0 < ry1;
}

bool vc4_draw_quads(uint32_t tex_pa, uint32_t tex_w, uint32_t tex_h, int dst_x, int dst_y,
		    float alpha, bool blend, const struct gpu_rect *parts, unsigned nparts,
		    float turn_c, float turn_s)
{
	static const uint8_t corners[6][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 },
					       { 0, 0 }, { 1, 1 }, { 0, 1 } };
	int x0, y0, x1, y1;
	unsigned rects = 0;
	uint32_t uniforms, vertices;

	if (frame.refused)
		return false;
	if ((tex_pa & ~TEX_P0_ADDR_MASK) || !tex_w || !tex_h || (tex_w & 3) || tex_w > TEX_MAX ||
	    tex_h > TEX_MAX) {
		refuse("texture layout");
		return false;
	}
	for (unsigned i = 0; i < nparts; i++)
		rects += clip_part(&parts[i], tex_w, tex_h, &x0, &y0, &x1, &y1);
	if (alpha <= 0.0f || !rects)
		return true;
	if (rects > (VERTEX_END - frame.vertex) / (6 * TEX_VERTEX_BYTES) ||
	    !take(&frame.uniform, UNIFORM_END, TEX_UNIFORMS * 4, 16, &uniforms) ||
	    !take(&frame.vertex, VERTEX_END, rects * 6 * TEX_VERTEX_BYTES, 16, &vertices)) {
		refuse("out of room");
		return false;
	}

	volatile uint32_t *u = vc4_ptr(uniforms);
	u[0] = float_bits(alpha > 1.0f ? 1.0f : alpha);
	u[1] = tex_pa;
	u[2] = TEX_P1_RGBA32R | (tex_h & 0x7ff) << 20 | (tex_w & 0x7ff) << 8 | TEX_P1_NEAREST |
	       TEX_P1_CLAMP;

	float cx = (float)frame.width * 0.5f, cy = (float)frame.height * 0.5f;
	uint32_t *v = vc4_ptr(vertices);
	for (unsigned i = 0; i < nparts; i++) {
		if (!clip_part(&parts[i], tex_w, tex_h, &x0, &y0, &x1, &y1))
			continue;
		for (unsigned k = 0; k < 6; k++) {
			int lx = corners[k][0] ? x1 : x0, ly = corners[k][1] ? y1 : y0;
			float dx = (float)(dst_x + lx) - cx, dy = (float)(dst_y + ly) - cy;
			v = put_position(v, cx + turn_c * dx - turn_s * dy,
					 cy + turn_s * dx + turn_c * dy);
			*v++ = float_bits((float)lx / (float)tex_w);
			*v++ = float_bits((float)ly / (float)tex_h);
		}
	}
	return emit_draw(blend ? FS_TEX_BLEND : FS_TEX, TEX_VERTEX_BYTES, TEX_VARYINGS,
			 TEX_UNIFORMS, uniforms, vertices, rects * 6);
}

bool vc4_draw_is_refused(void)
{
	return frame.refused;
}

bool vc4_draw_end(void)
{
	uint32_t off;
	if (!take(&frame.bcl, BCL_END, BCL_TAIL, 1, &off))
		return false;
	uint8_t *p = vc4_ptr(off);
	vc4_put8(&p, VC4_PACKET_INCREMENT_SEMAPHORE);
	vc4_put8(&p, VC4_PACKET_FLUSH);
	frame.refused = true;

	uint32_t rcl = vc4_pa(VC4_RCL_OFF);
	uint32_t len = vc4_build_rcl(vc4_ptr(VC4_RCL_OFF), frame.target, frame.width, frame.height,
				     CLEAR_BLACK, vc4_pa(VC4_TILE_ALLOC_OFF));
	return vc4_submit_cl(vc4_pa(VC4_BCL_OFF), vc4_pa(off) + BCL_TAIL, rcl, rcl + len, FRAME_MS);
}

#define DRAW_TEST_SIZE   128
#define DRAW_TEST_TEX_W  320
#define DRAW_TEST_TEX_H  16
#define DRAW_TEST_TEX_AT (VC4_SCRATCH_OFF + 0x10000u)
#define DRAW_TEST_TEX_X  104
#define DRAW_TEST_POISON 0xdeadbeefu
#define DRAW_TEST_SLACK  3

/* soft.c's 8-bit channel of a colour in [0, 1]. */
static uint32_t channel8(float v)
{
	int i = (int)(v * 255.0f + 0.5f);
	return i < 0 ? 0 : i > 255 ? 255 : (uint32_t)i;
}

static bool near_rgb(uint32_t px, const float rgb[3])
{
	for (int c = 0; c < 3; c++) {
		int got = (int)(px >> (16 - 8 * c) & 0xff), want = (int)channel8(rgb[c]);
		if (got - want > DRAW_TEST_SLACK || want - got > DRAW_TEST_SLACK)
			return false;
	}
	return true;
}

bool vc4_draw_selftest(void)
{
	/* On a 128-pixel square: an opaque triangle along the top, its corners at pixels (0, 0),
	 * (128, 0) and (0, 64), and a half-transparent blue one down the left, at (0, 0),
	 * (64, 128) and (0, 128). */
	/* clang-format off */
	static const float tris[] = {
		-1.0f, 1.0f,  0.0f, 1.0f, 1.0f, 0.5f, 0.25f, 1.0f,
		1.0f,  1.0f,  0.0f, 1.0f, 0.0f, 0.0f, 0.0f,  0.0f,
		-1.0f, 0.0f,  0.0f, 1.0f, 0.0f, 0.0f, 0.0f,  0.0f,
		-1.0f, 1.0f,  0.0f, 1.0f, 0.0f, 0.0f, 0.5f,  0.5f,
		0.0f,  -1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f,  0.0f,
		-1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f,  0.0f,
	};
	/* clang-format on */

	static const struct {
		uint8_t x, y;
		float rgb[3];
	} probes[] = {
		{ 100, 10, { 1.0f, 0.5f, 0.25f } }, /* the opaque one alone */
		{ 4, 30, { 0.5f, 0.25f, 0.625f } }, /* the blue one over it */
		{ 10, 100, { 0.0f, 0.0f, 0.5f } },  /* the blue one over black */
		{ 100, 100, { 0.0f, 0.0f, 0.0f } }, /* neither */
		{ 100, 117, { 0.0f, 0.0f, 0.0f } }, /* where a flipped frame has the opaque one */
		/* The 320x16 raster texture's four quadrants at x=304..320 (non-power-of-two width
		 * probe for HW-2898), drawn half-faded over black at (104, 104). */
		{ 108, 108, { 0xc0 * 0.5f / 255, 0x80 * 0.5f / 255, 0x40 * 0.5f / 255 } },
		{ 116, 108, { 0x00 * 0.5f / 255, 0xff * 0.5f / 255, 0x20 * 0.5f / 255 } },
		{ 108, 116, { 0x40 * 0.5f / 255, 0x00 * 0.5f / 255, 0xe0 * 0.5f / 255 } },
		{ 116, 116, { 0x10 * 0.5f / 255, 0x20 * 0.5f / 255, 0x30 * 0.5f / 255 } },
		/* The same 320x16 texture's bottom-left quadrant (alpha 0x80) half-faded over the
		 * opaque orange triangle at (64, 4): dst retention = 1 - (0x80/255)*0.5 = 0.749. */
		{ 68,
		  14,
		  { 0x40 * 0.5f / 255 + 1.0f * (1.0f - 0x80 * 0.5f / 255),
		    0x00 * 0.5f / 255 + 0.5f * (1.0f - 0x80 * 0.5f / 255),
		    0xe0 * 0.5f / 255 + 0.25f * (1.0f - 0x80 * 0.5f / 255) } },
	};

	/* The quadrants' premultiplied texels: top left, top right, bottom left, bottom right. */
	static const uint8_t quadrants[4][4] = {
		{ 0xc0, 0x80, 0x40, 0xff },
		{ 0x00, 0xff, 0x20, 0xff },
		{ 0x40, 0x00, 0xe0, 0x80 },
		{ 0x10, 0x20, 0x30, 0x40 },
	};

	volatile uint32_t *px = vc4_ptr(VC4_SCRATCH_OFF);
	struct gpu_target t = { vc4_pa(VC4_SCRATCH_OFF), DRAW_TEST_SIZE, DRAW_TEST_SIZE,
				DRAW_TEST_SIZE * 4, false };

	if (!vc4_clear_selftest())
		return false;
	vc4_draw_init();
	for (uint32_t i = 0; i < DRAW_TEST_SIZE * DRAW_TEST_SIZE; i++)
		px[i] = DRAW_TEST_POISON;
	/* Fill a 320-wide raster texture with zero except the rightmost 16x16 block, so any
	 * HW-2898 non-power-of-two row stride error reads the wrong pixels. */
	volatile uint8_t *tex = vc4_ptr(DRAW_TEST_TEX_AT);
	for (uint32_t i = 0; i < DRAW_TEST_TEX_W * DRAW_TEST_TEX_H * 4; i++)
		tex[i] = 0;
	for (uint32_t y = 0; y < DRAW_TEST_TEX_H; y++)
		for (uint32_t x = 0; x < 16; x++)
			for (uint32_t c = 0; c < 4; c++)
				tex[(y * DRAW_TEST_TEX_W + (DRAW_TEST_TEX_W - 16 + x)) * 4 + c] =
					quadrants[(y >= DRAW_TEST_TEX_H / 2) * 2 + (x >= 8)][c];
	const struct gpu_rect right_slice = { DRAW_TEST_TEX_W - 16, 0, 16, DRAW_TEST_TEX_H };
	vc4_draw_begin(&t);
	bool drawn = vc4_draw_triangles(tris, 8, 3, false) &&
		     vc4_draw_triangles(tris + 24, 8, 3, true) &&
		     vc4_draw_quads(vc4_pa(DRAW_TEST_TEX_AT), DRAW_TEST_TEX_W, DRAW_TEST_TEX_H,
				    DRAW_TEST_TEX_X - (DRAW_TEST_TEX_W - 16), DRAW_TEST_TEX_X, 0.5f,
				    true, &right_slice, 1, 1.0f, 0.0f) &&
		     vc4_draw_quads(vc4_pa(DRAW_TEST_TEX_AT), DRAW_TEST_TEX_W, DRAW_TEST_TEX_H,
				    64 - (DRAW_TEST_TEX_W - 16), 4, 0.5f, true, &right_slice, 1,
				    1.0f, 0.0f);
	if (!vc4_draw_end() || !drawn) {
		log_printf("v3d: draw self-test did not finish\n");
		return false;
	}
	for (unsigned i = 0; i < ARRAY_SIZE(probes); i++) {
		uint32_t got = px[probes[i].y * DRAW_TEST_SIZE + probes[i].x];
		if (!near_rgb(got, probes[i].rgb)) {
			log_printf(
				"v3d: draw self-test: pixel (%u, %u) is %08lx, wanted %02lx%02lx%02lx\n",
				probes[i].x, probes[i].y, got, channel8(probes[i].rgb[0]),
				channel8(probes[i].rgb[1]), channel8(probes[i].rgb[2]));
			return false;
		}
	}
	log_printf("v3d: draw self-test ok\n");
	return true;
}
