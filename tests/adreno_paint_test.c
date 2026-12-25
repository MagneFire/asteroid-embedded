#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "gpu/adreno.h"
#include "gpu/paint.c"

static const struct board test_board;
const struct board *board = &test_board;

#define LW 320
#define LH 320

static uint8_t pool[16 << 20] __attribute__((aligned(4096)));
static uint32_t pool_used;
static uint32_t pixels[LW * LH];
static bool blend_on, clipped, ready_on = true;
static uint8_t content[LH][LW], copied[LH][LW];
static unsigned failures, quads;

#define CHECK(c, ...)                                               \
	do {                                                        \
		if (!(c)) {                                         \
			printf("adreno_paint_test:%d: ", __LINE__); \
			printf(__VA_ARGS__);                        \
			printf("\n");                               \
			failures++;                                 \
		}                                                   \
	} while (0)

void log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
}

uint32_t time_us(void)
{
	return 0;
}

void dcache_clean_range(const void *addr, uint32_t size)
{
}

void dcache_invalidate_range(const void *addr, uint32_t size)
{
}

void dcache_clean_invalidate_range(const void *addr, uint32_t size)
{
}

void gpu_ring_submit(void)
{
}

bool adreno_ready(void)
{
	return ready_on;
}

void *adreno_alloc(uint32_t size, uint32_t align)
{
	uint32_t a = (pool_used + align - 1) & ~(align - 1);
	if (a + size > sizeof pool)
		return NULL;
	pool_used = a + size;
	return pool + a;
}

/* The GPU's 32-bit addresses are the low half of the pool's. */
static const float *host(uint32_t addr)
{
	return (const float *)(((uintptr_t)pool & ~(uintptr_t)0xffffffffu) | addr);
}

void adreno_draw_begin(const struct gpu_target *t)
{
}

bool adreno_draw_program(struct gpu_shader *vs, struct gpu_shader *fs)
{
	clipped = fs == &shader_g_fs;
	return true;
}

void adreno_draw_consts(int stage, unsigned first_vec4, const float *v, unsigned nvec4)
{
}

void adreno_draw_texture_format(int unit, uint32_t addr, uint32_t width, uint32_t height,
				uint32_t pitch_bytes, enum gpu_tex format)
{
}

void adreno_draw_invalidate_textures(void)
{
}

void adreno_draw_blend(bool premultiplied_over)
{
	blend_on = premultiplied_over;
}

void adreno_draw_submit(void)
{
}

bool adreno_draw_wait(void)
{
	return true;
}

void adreno_draw_triangles(uint32_t vbo_addr, unsigned stride, unsigned nattrs,
			   const uint8_t *attr_ncomp, unsigned nverts)
{
	const float *v = host(vbo_addr);
	for (unsigned q = 0; q + 6 <= nverts; q += 6, v += 6 * VERT_FLOATS) {
		float x0 = LW, y0 = LH, x1 = 0, y1 = 0;
		bool colour = false;
		for (int i = 0; i < 6; i++) {
			const float *p = v + i * VERT_FLOATS;
			float x = (p[0] + 1.0f) * LW / 2, y = (1.0f - p[1]) * LH / 2;
			x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1;
			y0 = y < y0 ? y : y0, y1 = y > y1 ? y : y1;
			colour |= p[6] || p[7] || p[8] || p[9];
		}
		quads++;
		for (int y = 0; y < LH; y++)
			for (int x = 0; x < LW; x++)
				if (x + 0.5f > x0 && x + 0.5f < x1 && y + 0.5f > y0 &&
				    y + 0.5f < y1) {
					if (colour)
						content[y][x] = 1;
					if (!blend_on && !clipped)
						copied[y][x] = 1;
				}
	}
}

static void check_bounds(const char *what, bool want_scan, uint32_t scan)
{
	struct paint_bounds k;
	CHECK(adreno_paint_bounds(pixels, &k), "%s: no bounds", what);
	CHECK(!adreno_paint_bounds(pixels, &k), "%s: the bounds were not taken", what);
	CHECK(!want_scan || k.scan == scan, "%s: scan %08x, not %08x", what, k.scan, scan);
	for (int y = 0; y < LH; y++) {
		int b = y / PAINT_BAND;
		for (int x = 0; x < LW; x++) {
			if (content[y][x] && !(k.scan >> b & 1))
				CHECK(x >= k.x0[b] && x < k.x1[b],
				      "%s: band %d drew %d,%d outside %d..%d", what, b, x, y,
				      k.x0[b], k.x1[b]);
			if (x >= k.cover_x0[b] && x < k.cover_x1[b])
				CHECK(copied[y][x],
				      "%s: band %d cleared %d..%d, but %d,%d was not copied", what,
				      b, k.cover_x0[b], k.cover_x1[b], x, y);
			if (failures > 20)
				exit(1);
		}
	}
	memset(content, 0, sizeof content);
	memset(copied, 0, sizeof copied);
}

static const int32_t whole[4] = { 0, 0, LW, LH };

static void begin(void)
{
	CHECK(adreno_paint_begin(pixels, LW, LH, LW), "paint_begin");
}

static void end(void)
{
	adreno_paint_end();
	adreno_paint_wait();
}

static uint8_t glyph[24 * 30], image[40 * 40 * 4];

int main(void)
{
	CHECK(((uintptr_t)pool >> 32) == (((uintptr_t)pool + sizeof pool) >> 32),
	      "the pool crosses 4 GiB");
	for (unsigned i = 0; i < sizeof glyph; i++)
		glyph[i] = (uint8_t)(i * 7);
	for (unsigned i = 0; i < sizeof image; i++)
		image[i] = (uint8_t)(i * 13 | 1);

	begin();
	const int32_t dirty[4] = { 17, 40, 389, 120 };
	adreno_paint_rect(17, 40, 389, 120, dirty, 0, true);
	adreno_paint_rect(86.4f, 50.2f, 285.6f, 70.7f, dirty, 0xff00ff00u, false);
	adreno_paint_texture(glyph, 24, 24, 30, PAINT_ALPHA, 54, 60, 24, 30, dirty, 0xffffffffu,
			     true);
	adreno_paint_texture(image, 160, 40, 40, PAINT_RGBA, 300, 70, 60, 60, dirty, 0xffffffffu,
			     false);
	end();
	check_bounds("background and items", true, 0);

	begin();
	const float radii[4] = { 12, 30, 0, 50 }, none[4] = { 0, 0, 0, 0 };
	const int32_t part[4] = { 0, 100, 200, 260 };
	CHECK(adreno_paint_rounded(20.5f, 90.5f, 180.25f, 250.75f, radii, 3, part, 0xff2040ffu,
				   0xffffffffu),
	      "rounded");
	CHECK(adreno_paint_rounded(150, 150, 230, 230, radii, 0, whole, 0x80808080u, 0),
	      "rounded without border");
	CHECK(adreno_paint_rounded(240, 10, 300, 40, none, 2, whole, 0, 0xff0000ffu),
	      "border only");
	end();
	check_bounds("rounded", true, 0);

	begin();
	adreno_paint_rounded_clip((const float[5]){ 40, 40, 280, 280, 60 });
	adreno_paint_rect(40, 40, 280, 280, whole, 0xff112233u, true);
	adreno_paint_rounded_clip(NULL);
	end();
	check_bounds("rounded clip", true, 0);

	begin();
	adreno_paint_rect(-20, -20, 400, 10, whole, 0xff00ff00u, false);
	adreno_paint_cpu(33, 70);
	adreno_paint_rect(0, 300, 320, 320, whole, 0, true);
	end();
	check_bounds("CPU rows", true, 1u << 2 | 1u << 3 | 1u << 4);

	begin();
	adreno_paint_rect(10, 10, 20, 20, whole, 0xff00ff00u, false);
	end();
	begin();
	adreno_paint_rect(0, 0, 320, 32, whole, 0, true);
	adreno_paint_rect(200, 5, 210, 15, whole, 0xff00ff00u, false);
	end();
	check_bounds("two repaints", true, 0);

	begin();
	adreno_paint_rect(10, 10, 20, 20, whole, 0xff00ff00u, false);
	end();
	ready_on = false;
	CHECK(!adreno_paint_begin(pixels, LW, LH, LW), "paint_begin without the GPU");
	ready_on = true;
	struct paint_bounds k;
	CHECK(!adreno_paint_bounds(pixels, &k), "bounds of a layer the CPU painted");
	memset(content, 0, sizeof content);
	memset(copied, 0, sizeof copied);

	CHECK(quads > 20, "only %u quads drawn", quads);
	if (failures)
		return 1;
	printf("adreno_paint_test: ok\n");
	return 0;
}
