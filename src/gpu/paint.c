/* The UI's drawing on the GPU. Everything is a texel times a colour, so
 * consecutive items batch into one draw until the texture or the blend
 * changes. Glyphs, alpha maps and the corners of rounded rectangles live
 * in an 8-bit atlas whose first texels are white, which plain rectangles
 * sample; images live in an RGBA atlas, premultiplied on the way in.
 * Texels drawn at their own size are sampled as they are, scaled ones
 * filtered linearly.
 * Both are filled shelf by shelf in uncached memory and both start over
 * when either is full. A rounded rectangle is its corners, drawn from
 * coverage masks made once per radius and border, and plain rectangles
 * for the rest. The layer is cached memory: rows the CPU wrote are
 * cleaned before the GPU blends over them, and the rows the GPU drew are
 * invalidated once it is done. adreno_paint_end does not wait for that: the
 * rows are noted and invalidated by adreno_paint_wait, and the vertices of
 * submissions in flight are kept until then. While a rounded clip is set,
 * draws use shader g, which multiplies each pixel by its coverage of the
 * rounded rectangle. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "soc/mmu.h"
#include "adreno.h"
#include "draw.h"
#include "paint.h"
#include "ui/ui.h"
#include "shaders.h"

#define ALPHA_W     1024
#define ALPHA_H     1024
#define IMAGE_W     512
#define IMAGE_H     512
#define SLOTS       2048
#define VERT_FLOATS 10
#define VERTS       (6 * 4096)
#define MAX_RADIUS  96
#define CORNER_KEY  0xf0000000u

enum {
	NONE = -1,
	TEX_ALPHA,
	TEX_IMAGE,
	TEX_IMAGE_ALPHA,
	TEX_LINEAR = 4
};

struct atlas {
	uint8_t *texels;
	uint32_t width, height, bpp, x, y, row_h;
	bool changed;
};

static struct atlas atlases[2] = {
	{ .width = ALPHA_W, .height = ALPHA_H, .bpp = 1 },
	{ .width = IMAGE_W, .height = IMAGE_H, .bpp = 4 },
};

static struct slot {
	const uint8_t *key;
	uint32_t sum, checked;
	uint16_t x, y, w, h;
	uint8_t atlas;
} slots[SLOTS];

static struct gpu_target target;
static uint32_t *layer;
static float *verts;
static unsigned nverts, first;
static int kind = NONE;
static bool copy_mode, begun, drawn, ready;
static bool rounded, rounded_prog, have_prog;
static float rounded_clip[5];
static int dirty_y0, dirty_y1;
/* Counts paint_begin calls. An image drawn in a pass stays held by its
 * item for the rest of it, so its texels are only checked once a pass. */
static uint32_t pass;
/* An alpha map can be freed and its address reused within a pass, but
 * only for one made since, so checked ones are good until then. */
static uint32_t alpha_checks = 1;
/* For the frame trace: textures looked up, bytes checksummed, bytes
 * copied in, atlas resets. */
static uint32_t counts[4];

void adreno_paint_counts(uint32_t out[4])
{
	memcpy(out, counts, sizeof counts);
}

static struct {
	uint32_t *layer;
	uint32_t pitch;
	int y0, y1;
} pending[8];

static unsigned npending;
static uint32_t waits, wait_us;

/* What each layer's repaints drew since paint_get_bounds last asked, as
 * sgx_paint.c keeps it. A layer the GPU could not paint is left out, as
 * the CPU then draws all of it unseen. */
#define BOUNDS 8

static struct bounds {
	const uint32_t *layer;
	int16_t x0[PAINT_BANDS], x1[PAINT_BANDS], cover_x0[PAINT_BANDS], cover_x1[PAINT_BANDS];
	uint32_t scan;
} bounds[BOUNDS], *bnd;

static int floor_px(float v)
{
	int i = (int)v;
	return (float)i > v ? i - 1 : i;
}

static int ceil_px(float v)
{
	int i = (int)v;
	return (float)i < v ? i + 1 : i;
}

static void note(float fx0, float fy0, float fx1, float fy1)
{
	if (!bnd)
		return;
	int x0 = floor_px(fx0), y0 = floor_px(fy0), x1 = ceil_px(fx1), y1 = ceil_px(fy1);
	x0 = x0 < 0 ? 0 : x0;
	y0 = y0 < 0 ? 0 : y0;
	x1 = x1 > (int)target.width ? (int)target.width : x1;
	y1 = y1 > (int)target.height ? (int)target.height : y1;
	if (x0 >= x1 || y0 >= y1)
		return;
	for (int b = y0 / PAINT_BAND; b <= (y1 - 1) / PAINT_BAND && b < PAINT_BANDS; b++) {
		if (x0 < bnd->x0[b])
			bnd->x0[b] = (int16_t)x0;
		if (x1 > bnd->x1[b])
			bnd->x1[b] = (int16_t)x1;
	}
}

/* A copy over the pixels it covers whole replaces them in whole bands. */
static void note_clear(float fx0, float fy0, float fx1, float fy1, const int32_t clip[4])
{
	if (!bnd || rounded)
		return;
	int x0 = ceil_px(fx0), y0 = ceil_px(fy0), x1 = floor_px(fx1), y1 = floor_px(fy1);
	x0 = x0 > clip[0] ? x0 : clip[0];
	y0 = y0 > clip[1] ? y0 : clip[1];
	x1 = x1 < clip[2] ? x1 : clip[2];
	y1 = y1 < clip[3] ? y1 : clip[3];
	x0 = x0 < 0 ? 0 : x0;
	x1 = x1 > (int)target.width ? (int)target.width : x1;
	if (x0 >= x1 || y0 >= y1)
		return;
	for (int b = (y0 + PAINT_BAND - 1) / PAINT_BAND;
	     (b + 1) * PAINT_BAND <= y1 && b < PAINT_BANDS; b++) {
		bool joins = bnd->cover_x0[b] < bnd->cover_x1[b] && x0 <= bnd->cover_x1[b] &&
			     x1 >= bnd->cover_x0[b];
		if (joins || x1 - x0 > bnd->cover_x1[b] - bnd->cover_x0[b]) {
			bnd->cover_x0[b] =
				(int16_t)(joins && bnd->cover_x0[b] < x0 ? bnd->cover_x0[b] : x0);
			bnd->cover_x1[b] =
				(int16_t)(joins && bnd->cover_x1[b] > x1 ? bnd->cover_x1[b] : x1);
		}
	}
}

static void note_rows(uint32_t y0, uint32_t y1)
{
	if (!bnd)
		return;
	for (uint32_t b = y0 / PAINT_BAND; b < PAINT_BANDS && b * PAINT_BAND < y1; b++)
		bnd->scan |= 1u << b;
}

static struct bounds *bounds_of(const uint32_t *buf)
{
	for (struct bounds *b = bounds; b < bounds + BOUNDS; b++)
		if (b->layer == buf)
			return b;
	return NULL;
}

static void bounds_begin(const uint32_t *buf)
{
	bnd = bounds_of(buf);
	if (bnd)
		return;
	bnd = bounds_of(NULL);
	if (!bnd)
		return;
	bnd->layer = buf;
	bnd->scan = 0;
	for (int b = 0; b < PAINT_BANDS; b++) {
		bnd->x0[b] = bnd->cover_x0[b] = (int16_t)target.width;
		bnd->x1[b] = bnd->cover_x1[b] = 0;
	}
}

static void bounds_drop(const uint32_t *buf)
{
	struct bounds *b = bounds_of(buf);
	if (b)
		b->layer = NULL;
	bnd = NULL;
}

bool adreno_paint_get_bounds(const uint32_t *buf, struct paint_bounds *out)
{
	struct bounds *b = bounds_of(buf);
	if (!b || !buf)
		return false;
	memcpy(out->x0, b->x0, sizeof b->x0);
	memcpy(out->x1, b->x1, sizeof b->x1);
	memcpy(out->cover_x0, b->cover_x0, sizeof b->cover_x0);
	memcpy(out->cover_x1, b->cover_x1, sizeof b->cover_x1);
	out->scan = b->scan;
	b->layer = NULL;
	if (bnd == b)
		bnd = NULL;
	return true;
}

static bool setup(void)
{
	if (ready)
		return true;
	for (int i = 0; i < 2; i++) {
		struct atlas *a = &atlases[i];
		a->texels = adreno_alloc(a->width * a->height * a->bpp, 4096);
		if (!a->texels)
			return false;
	}
	verts = adreno_alloc(VERTS * VERT_FLOATS * 4, 64);
	if (!verts)
		return false;
	ready = true;
	return true;
}

static void reset(void)
{
	memset(slots, 0, sizeof slots);
	for (int i = 0; i < 2; i++)
		atlases[i].x = atlases[i].y = atlases[i].row_h = 0;
	struct atlas *a = &atlases[0];
	for (int row = 0; row < 2; row++)
		memset(a->texels + row * a->width, 0xff, 2);
	a->x = 3;
	a->row_h = 2;
}

static void flush(void)
{
	if (nverts == first)
		return;
	if (!begun) {
		adreno_draw_begin(&target);
		have_prog = false;
		begun = true;
		drawn = false;
		for (int i = 0; i < 2; i++)
			atlases[i].changed = false;
	}
	if (!have_prog || rounded != rounded_prog) {
		if (rounded)
			adreno_draw_program(&shader_g_vs, &shader_g_fs);
		else
			adreno_draw_program(&shader_f_vs, &shader_f_fs);
		have_prog = true;
		rounded_prog = rounded;
	}
	if (rounded) {
		const float *c = rounded_clip;
		float w = (float)target.width / 2, h = (float)target.height / 2,
		      cx = (c[0] + c[2]) / 2, cy = (c[1] + c[3]) / 2;
		float hx = (c[2] - c[0]) / 2 - c[4], hy = (c[3] - c[1]) / 2 - c[4];
		adreno_draw_consts(GPU_STAGE_VS, 0, (const float[]){ w, -h, w, h, cx, cy, 0, 0 },
				   2);
		adreno_draw_consts(GPU_STAGE_FS, 0, (const float[]){ 0, 0, hx, hy, c[4], 0, 0, 0 },
				   2);
	}
	int t = kind & ~TEX_LINEAR;
	struct atlas *a = &atlases[t == TEX_ALPHA ? 0 : 1];
	if (drawn && a->changed)
		adreno_draw_invalidate_textures();
	a->changed = false;
	adreno_draw_texture_format(0, (uint32_t)(uintptr_t)a->texels, a->width, a->height,
				   a->width * a->bpp,
				   (t == TEX_ALPHA ? GPU_TEX_ALPHA :
				    t == TEX_IMAGE ? GPU_TEX_RGBA :
						     GPU_TEX_RGBA_ALPHA) |
					   (kind & TEX_LINEAR ? GPU_TEX_LINEAR : 0));
	adreno_draw_blend(!copy_mode);
	adreno_draw_triangles((uint32_t)(uintptr_t)(verts + first * VERT_FLOATS), VERT_FLOATS * 4,
			      3, (const uint8_t[]){ 4, 2, 4 }, nverts - first);
	drawn = true;
	first = nverts;
}

/* Ends the layer's submission and notes the rows it draws. */
static void submit(void)
{
	flush();
	if (begun)
		adreno_draw_submit();
	begun = false;
	if (dirty_y0 < dirty_y1)
		pending[npending++] =
			(typeof(pending[0])){ layer, target.pitch_bytes, dirty_y0, dirty_y1 };
	dirty_y0 = (int)target.height;
	dirty_y1 = 0;
}

void adreno_paint_rounded_clip(const float *clip)
{
	bool on = clip != NULL;
	if (on == rounded && (!on || !memcmp(clip, rounded_clip, sizeof rounded_clip)))
		return;
	flush();
	rounded = on;
	if (on)
		memcpy(rounded_clip, clip, sizeof rounded_clip);
}

void adreno_paint_wait(void)
{
	if (!npending && nverts == 0)
		return;
	uint32_t t0 = time_us();
	if (!adreno_draw_wait())
		log_printf("paint: draw did not complete\n");
	waits++;
	wait_us += time_us() - t0;
	for (unsigned i = 0; i < npending; i++)
		dcache_invalidate_range(pending[i].layer + pending[i].y0 * (pending[i].pitch / 4),
					(uint32_t)(pending[i].y1 - pending[i].y0) *
						pending[i].pitch);
	npending = 0;
	nverts = first = 0;
}

void adreno_paint_sync(void)
{
	submit();
	adreno_paint_wait();
}

void adreno_paint_log(void)
{
	if (waits)
		log_printf("paint: %lu waits, %lu us waiting\n", waits, wait_us);
	waits = wait_us = 0;
}

bool adreno_paint_begin(uint32_t *buf, uint32_t width, uint32_t height, uint32_t stride_px)
{
	if (!adreno_is_ready() || !setup()) {
		bounds_drop(buf);
		return false;
	}
	rounded = false;
	bool busy = npending == ARRAY_SIZE(pending);
	for (unsigned i = 0; i < npending; i++)
		busy |= pending[i].layer == buf;
	/* The CPU may write the layer without asking first. */
	if (busy)
		adreno_paint_wait();
	if (!atlases[0].row_h)
		reset();
	pass++;
	layer = buf;
	target =
		(struct gpu_target){ (uint32_t)(uintptr_t)buf, width, height, stride_px * 4, true };
	bounds_begin(buf);
	kind = NONE;
	dirty_y0 = (int)height;
	dirty_y1 = 0;
	return true;
}

void adreno_paint_end(void)
{
	submit();
	layer = NULL;
	bnd = NULL;
}

void adreno_paint_cpu(uint32_t y0, uint32_t y1)
{
	if (layer)
		note_rows(y0, y1);
	if (layer && y0 < y1)
		dcache_clean_invalidate_range(layer + y0 * (target.pitch_bytes / 4),
					      (y1 - y0) * target.pitch_bytes);
}

/* Switches to texture k and the blend with room for n more quads. */
static void use(int k, bool copy, unsigned n)
{
	if (k == kind && copy == copy_mode && nverts + 6 * n <= VERTS)
		return;
	flush();
	if (nverts + 6 * n > VERTS)
		adreno_paint_sync();
	kind = k;
	copy_mode = copy;
}

/* One quad: (x0, y0)-(x1, y1) in layer pixels cut to the clip, with the
 * texture coordinates following the cut. */
static void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
		 const int32_t clip[4], uint32_t color)
{
	float nx0 = x0 > (float)clip[0] ? x0 : (float)clip[0],
	      ny0 = y0 > (float)clip[1] ? y0 : (float)clip[1];
	float nx1 = x1 < (float)clip[2] ? x1 : (float)clip[2],
	      ny1 = y1 < (float)clip[3] ? y1 : (float)clip[3];
	if (nx0 >= nx1 || ny0 >= ny1)
		return;
	float du = (u1 - u0) / (x1 - x0), dv = (v1 - v0) / (y1 - y0);
	u1 = u0 + (nx1 - x0) * du;
	u0 = u0 + (nx0 - x0) * du;
	v1 = v0 + (ny1 - y0) * dv;
	v0 = v0 + (ny0 - y0) * dv;
	float w = (float)target.width, h = (float)target.height;
	float r = (float)(color & 0xff) / 255.0f, g = (float)((color >> 8) & 0xff) / 255.0f;
	float b = (float)((color >> 16) & 0xff) / 255.0f, a = (float)(color >> 24) / 255.0f;
	const float c[6][4] = {
		{ nx0, ny0, u0, v0 }, { nx1, ny0, u1, v0 }, { nx0, ny1, u0, v1 },
		{ nx1, ny0, u1, v0 }, { nx1, ny1, u1, v1 }, { nx0, ny1, u0, v1 },
	};
	float *o = verts + nverts * VERT_FLOATS;
	for (int i = 0; i < 6; i++, o += VERT_FLOATS) {
		o[0] = 2.0f * c[i][0] / w - 1.0f;
		o[1] = 1.0f - 2.0f * c[i][1] / h;
		o[2] = 0.0f;
		o[3] = 1.0f;
		o[4] = c[i][2];
		o[5] = c[i][3];
		o[6] = r;
		o[7] = g;
		o[8] = b;
		o[9] = a;
	}
	nverts += 6;
	if (color)
		note(nx0, ny0, nx1, ny1);
	if ((int)ny0 < dirty_y0)
		dirty_y0 = (int)ny0;
	if ((int)(ny1 + 0.999f) > dirty_y1)
		dirty_y1 = (int)(ny1 + 0.999f);
}

static void solid(float x0, float y0, float x1, float y1, const int32_t clip[4], uint32_t color)
{
	float u = 1.0f / ALPHA_W, v = 1.0f / ALPHA_H;
	quad(x0, y0, x1, y1, u, v, u, v, clip, color);
}

void adreno_paint_rect(float x0, float y0, float x1, float y1, const int32_t clip[4],
		       uint32_t color, bool copy)
{
	if (!layer)
		return;
	use(TEX_ALPHA, copy, 1);
	solid(x0, y0, x1, y1, clip, color);
	if (copy)
		note_clear(x0, y0, x1, y1, clip);
}

static struct slot *find(const uint8_t *key, uint32_t w, uint32_t h, unsigned atlas, bool *found)
{
	unsigned i = (unsigned)((uintptr_t)key >> 2) * 2654435761u % SLOTS;
	for (unsigned n = 0; n < SLOTS; n++, i = (i + 1) % SLOTS) {
		struct slot *s = &slots[i];
		if (!s->key) {
			*found = false;
			return s;
		}
		if (s->key == key && s->w == w && s->h == h && s->atlas == atlas) {
			*found = true;
			return s;
		}
	}
	return NULL;
}

static bool place(struct atlas *a, uint32_t w, uint32_t h, uint32_t *x, uint32_t *y)
{
	if (a->x + w > a->width) {
		a->y += a->row_h + 1;
		a->x = 0;
		a->row_h = 0;
	}
	if (w > a->width || a->y + h > a->height)
		return false;
	*x = a->x;
	*y = a->y;
	a->x += w + 1;
	if (h > a->row_h)
		a->row_h = h;
	return true;
}

static void copy_in(struct atlas *a, uint32_t x, uint32_t y, const uint8_t *data, uint32_t stride,
		    uint32_t w, uint32_t h, int format)
{
	for (uint32_t r = 0; r < h; r++) {
		const uint8_t *s = data + r * stride;
		uint8_t *d = a->texels + ((y + r) * a->width + x) * a->bpp;
		if (format == PAINT_ALPHA || format == PAINT_RGBA_PREMULTIPLIED) {
			memcpy(d, s, w * a->bpp);
			continue;
		}
		unsigned n = format == PAINT_RGB ? 3 : 4;
		for (uint32_t c = 0; c < w; c++, d += 4) {
			uint32_t al = format == PAINT_RGB ? 255 : s[c * 4 + 3];
			d[0] = (uint8_t)(s[c * n] * al / 255);
			d[1] = (uint8_t)(s[c * n + 1] * al / 255);
			d[2] = (uint8_t)(s[c * n + 2] * al / 255);
			d[3] = (uint8_t)al;
		}
	}
	a->changed = true;
}

/* Texels in the UI heap, such as glyphs rasterised at run time, can be
 * freed and their address reused for others, so those are told apart by
 * a checksum of their contents as well. */
static uint32_t checksum(const uint8_t *data, uint32_t stride, uint32_t bytes, uint32_t height)
{
	uint32_t sum[4] = { 2166136261u, 1, 2, 3 };
	if ((uintptr_t)data < UI_HEAP_START || (uintptr_t)data >= UI_HEAP_END)
		return 0;
	/* Four words at a time, each into its own sum, as one sum waits for
	 * every multiply. */
	for (uint32_t r = 0; r < height; r++) {
		const uint8_t *p = data + r * stride;
		uint32_t c = 0;
		for (; c + 16 <= bytes; c += 16)
			for (unsigned i = 0; i < 4; i++) {
				uint32_t w;
				__builtin_memcpy(&w, p + c + i * 4, 4);
				sum[i] = (sum[i] ^ w) * 16777619u;
			}
		for (; c < bytes; c++)
			sum[0] = (sum[0] ^ p[c]) * 16777619u;
	}
	return sum[0] ^ (sum[1] * 3) ^ (sum[2] * 5) ^ (sum[3] * 7);
}

void adreno_paint_recheck_alpha(void)
{
	alpha_checks++;
}

/* The atlas slot holding the texels for key, copied in from data (or
 * made by make) on first use; the atlases start over, once the GPU is
 * done with them, when there is no room. */
static struct slot *lookup(const uint8_t *key, const uint8_t *data, uint32_t stride, uint32_t width,
			   uint32_t height, int format, void (*make)(uint8_t *out, uint32_t key))
{
	unsigned n = format == PAINT_ALPHA ? 0 : 1;
	struct atlas *a = &atlases[n];
	bool found = false;
	struct slot *s = find(key, width, height, n, &found);
	uint32_t check = format == PAINT_ALPHA ? alpha_checks : pass;
	counts[0]++;
	if (found && s->checked == check)
		return s;
	uint32_t sum = make ? 0 :
			      checksum(data, stride,
				       width * (format == PAINT_ALPHA ? 1 :
						format == PAINT_RGB   ? 3 :
									4),
				       height);
	if (!make)
		counts[1] += width * height * (n ? 4 : 1);
	if (found && s->sum == sum) {
		s->checked = check;
		return s;
	}
	uint32_t x, y;
	if (!s || !place(a, width, height, &x, &y)) {
		adreno_paint_sync();
		reset();
		counts[3]++;
		s = find(key, width, height, n, &found);
		if (!s || !place(a, width, height, &x, &y))
			return NULL;
	}
	if (make) {
		static uint8_t mask[MAX_RADIUS * MAX_RADIUS];
		make(mask, (uint32_t)(uintptr_t)key);
		data = mask;
		stride = width;
	}
	copy_in(a, x, y, data, stride, width, height, format);
	counts[2] += width * height * a->bpp;
	*s = (struct slot){
		key,       sum, check, (uint16_t)x, (uint16_t)y, (uint16_t)width, (uint16_t)height,
		(uint8_t)n
	};
	return s;
}

bool adreno_paint_texture(const uint8_t *data, uint32_t stride, uint32_t width, uint32_t height,
			  int format, int dx, int dy, int dw, int dh, const int32_t clip[4],
			  uint32_t tint, bool colorize)
{
	if (!layer || format < PAINT_RGB || format > PAINT_ALPHA || !width || !height || dw <= 0 ||
	    dh <= 0)
		return false;
	struct slot *s = lookup(data, data, stride, width, height, format, NULL);
	if (!s)
		return false;
	struct atlas *a = &atlases[s->atlas];
	int k = s->atlas == 0 ? TEX_ALPHA : colorize ? TEX_IMAGE_ALPHA : TEX_IMAGE;
	use(k | ((uint32_t)dw != width || (uint32_t)dh != height ? TEX_LINEAR : 0), false, 1);
	quad((float)dx, (float)dy, (float)(dx + dw), (float)(dy + dh), (float)s->x / a->width,
	     (float)s->y / a->height, (float)(s->x + s->w) / a->width,
	     (float)(s->y + s->h) / a->height, clip, tint);
	return true;
}

static float root(float x)
{
#if defined(__arm__) && !defined(HOST_TEST)
	float r;
	__asm__("vsqrt.f32 %0, %1" : "=t"(r) : "t"(x));
	return r;
#else
	return __builtin_sqrtf(x);
#endif
}

/* Coverage of a top-left corner of radius r (bits 8-15 of the key) with
 * a border of width b (bits 0-7): the area inside the border, or with
 * bit 16 set the border itself. */
static void corner(uint8_t *out, uint32_t key)
{
	int radius = (key >> 8) & 0xff, b = key & 0xff;
	bool ring = key & 0x10000;
	for (int y = 0; y < radius; y++)
		for (int x = 0; x < radius; x++) {
			float dx = (float)radius - (x + 0.5f), dy = (float)radius - (y + 0.5f),
			      d = root(dx * dx + dy * dy);
			float outer = 0.5f - (d - (float)radius),
			      inner = 0.5f - (d - (float)(radius - b));
			outer = outer < 0.0f ? 0.0f : outer > 1.0f ? 1.0f : outer;
			inner = inner < 0.0f ? 0.0f : inner > 1.0f ? 1.0f : inner;
			out[y * radius + x] =
				(uint8_t)((ring ? outer - inner : inner) * 255.0f + 0.5f);
		}
}

static int max3(int a, int b, int c)
{
	return a > b ? (a > c ? a : c) : (b > c ? b : c);
}

bool adreno_paint_rounded(float x0, float y0, float x1, float y1, const float radii[4],
			  float border, const int32_t clip[4], uint32_t fill, uint32_t edge)
{
	if (!layer)
		return false;
	int r[4], b = (int)border;
	float half = (x1 - x0 < y1 - y0 ? x1 - x0 : y1 - y0) / 2.0f;
	for (int i = 0; i < 4; i++) {
		r[i] = (int)(radii[i] < half ? radii[i] : half);
		if (r[i] > MAX_RADIUS)
			return false;
		if (r[i] <= b)
			r[i] = 0;
	}
	/* Corners in the order of the radii, top left, top right, bottom
	 * right and bottom left, each the top-left mask flipped into place. */
	const float cx[4] = { x0, x1, x1, x0 }, cy[4] = { y0, y0, y1, y1 };
	const bool flip_x[4] = { false, true, true, false },
		   flip_y[4] = { false, false, true, true };
	for (int i = 0; i < 4; i++) {
		if (!r[i])
			continue;
		for (int ring = 0; ring < (b ? 2 : 1); ring++) {
			uint32_t key = CORNER_KEY | (uint32_t)ring << 16 | (uint32_t)r[i] << 8 |
				       (uint32_t)b;
			struct slot *s = lookup((const uint8_t *)(uintptr_t)key, NULL, 0, r[i],
						r[i], PAINT_ALPHA, corner);
			if (!s)
				return false;
			use(TEX_ALPHA, false, 1);
			float u0 = (float)s->x / ALPHA_W, v0 = (float)s->y / ALPHA_H;
			float u1 = (float)(s->x + r[i]) / ALPHA_W,
			      v1 = (float)(s->y + r[i]) / ALPHA_H;
			float qx0 = flip_x[i] ? cx[i] - r[i] : cx[i],
			      qy0 = flip_y[i] ? cy[i] - r[i] : cy[i];
			quad(qx0, qy0, qx0 + r[i], qy0 + r[i], flip_x[i] ? u1 : u0,
			     flip_y[i] ? v1 : v0, flip_x[i] ? u0 : u1, flip_y[i] ? v0 : v1, clip,
			     ring ? edge : fill);
		}
	}
	/* The fill inside the border, in a band along the top, the middle and
	 * a band along the bottom, then the straight parts of the border. */
	float bf = (float)b, tl = (float)(r[0] > b ? r[0] : b), tr = (float)(r[1] > b ? r[1] : b);
	float br = (float)(r[2] > b ? r[2] : b), bl = (float)(r[3] > b ? r[3] : b);
	float top = (float)max3(r[0], r[1], b), bottom = (float)max3(r[2], r[3], b);
	use(TEX_ALPHA, false, 13);
	solid(x0 + tl, y0 + bf, x1 - tr, y0 + top, clip, fill);
	solid(x0 + bf, y0 + tl, x0 + tl, y0 + top, clip, fill);
	solid(x1 - tr, y0 + tr, x1 - bf, y0 + top, clip, fill);
	solid(x0 + bf, y0 + top, x1 - bf, y1 - bottom, clip, fill);
	solid(x0 + bl, y1 - bottom, x1 - br, y1 - bf, clip, fill);
	solid(x0 + bf, y1 - bottom, x0 + bl, y1 - bl, clip, fill);
	solid(x1 - br, y1 - bottom, x1 - bf, y1 - br, clip, fill);
	if (b) {
		solid(x0 + r[0], y0, x1 - r[1], y0 + bf, clip, edge);
		solid(x0 + r[3], y1 - bf, x1 - r[2], y1, clip, edge);
		solid(x0, y0 + tl, x0 + bf, y1 - bl, clip, edge);
		solid(x1 - bf, y0 + tr, x1, y1 - br, clip, edge);
	}
	return true;
}
