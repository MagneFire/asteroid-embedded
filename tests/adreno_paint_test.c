#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "soc/mmu.h"
#include "board/board.h"
#include "gpu/adreno.h"
#undef UI_HEAP_START
#undef UI_HEAP_END
#define UI_HEAP_START ((uintptr_t)ui_heap)
#define UI_HEAP_END   (UI_HEAP_START + sizeof ui_heap)
static uint8_t ui_heap[24 * 30];
#include "gpu/paint.c"
#include "check.h"

static const struct board test_board;
const struct board *board = &test_board;

#define LW 320
#define LH 320

static uint8_t pool[16 << 20] __attribute__((aligned(4096)));
static uint32_t pool_used;
static uint32_t pixels[LW * LH];
static bool blend_on, clipped, ready_on = true;
static uint8_t content[LH][LW], copied[LH][LW];
static unsigned quads;

void log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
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

bool adreno_is_ready(void)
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
	CHECKF(adreno_paint_get_bounds(pixels, &k), "%s: no bounds", what);
	CHECKF(!adreno_paint_get_bounds(pixels, &k), "%s: the bounds were not taken", what);
	CHECKF(!want_scan || k.scan == scan, "%s: scan %08x, not %08x", what, k.scan, scan);
	for (int y = 0; y < LH; y++) {
		int b = y / PAINT_BAND;
		for (int x = 0; x < LW; x++) {
			if (content[y][x] && !(k.scan >> b & 1))
				CHECKF(x >= k.x0[b] && x < k.x1[b],
				       "%s: band %d drew %d,%d outside %d..%d", what, b, x, y,
				       k.x0[b], k.x1[b]);
			if (x >= k.cover_x0[b] && x < k.cover_x1[b])
				CHECKF(copied[y][x],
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
	CHECKF(adreno_paint_begin(pixels, LW, LH, LW), "paint_begin");
}

static void end(void)
{
	adreno_paint_end();
	adreno_paint_wait();
}

/* What the atlas has for the glyph at ui_heap, drawn once more. */
static uint8_t drawn_texel(void)
{
	begin();
	adreno_paint_texture(ui_heap, 24, 24, 30, PAINT_ALPHA, 0, 0, 24, 30, whole, 0xffffffffu,
			     true);
	bool found;
	const struct slot *slot = find(ui_heap, 24, 30, 0, &found);
	CHECKF(found, "a glyph drawn is not in the atlas");
	uint8_t texel = atlases[0].texels[slot->y * ALPHA_W + slot->x];
	end();
	return texel;
}

/* An alpha map is compared once, and again when another can be at its
 * address. */
static void check_rechecks(void)
{
	memset(ui_heap, 10, sizeof ui_heap);
	adreno_paint_recheck_alpha();
	CHECKF(drawn_texel() == 10, "a glyph");
	uint32_t hashed = counts[1];
	drawn_texel();
	CHECKF(counts[1] == hashed, "a glyph is compared on each repaint");
	memset(ui_heap, 20, sizeof ui_heap);
	adreno_paint_recheck_alpha();
	CHECKF(drawn_texel() == 20, "another glyph at the address of a freed one");
	hashed = counts[1];
	adreno_paint_recheck_alpha();
	drawn_texel();
	CHECKF(counts[1] > hashed && drawn_texel() == 20, "a glyph compared again");
}

static uint8_t glyph[24 * 30], image[40 * 40 * 4];

int main(void)
{
	CHECKF(((uintptr_t)pool >> 32) == (((uintptr_t)pool + sizeof pool) >> 32),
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
	CHECKF(adreno_paint_rounded(20.5f, 90.5f, 180.25f, 250.75f, radii, 3, part, 0xff2040ffu,
				    0xffffffffu),
	       "rounded");
	CHECKF(adreno_paint_rounded(150, 150, 230, 230, radii, 0, whole, 0x80808080u, 0),
	       "rounded without border");
	CHECKF(adreno_paint_rounded(240, 10, 300, 40, none, 2, whole, 0, 0xff0000ffu),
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
	check_rechecks();

	ready_on = false;
	CHECKF(!adreno_paint_begin(pixels, LW, LH, LW), "paint_begin without the GPU");
	ready_on = true;
	struct paint_bounds k;
	CHECKF(!adreno_paint_get_bounds(pixels, &k), "bounds of a layer the CPU painted");
	memset(content, 0, sizeof content);
	memset(copied, 0, sizeof copied);

	CHECKF(quads > 20, "only %u quads drawn", quads);
	if (failures)
		return 1;
	printf("adreno_paint_test: ok\n");
	return 0;
}
