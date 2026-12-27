/* The drawing calls of draw.h, a3xx.h and paint.h on tetra: each frame goes to the V3D
 * (vc4_draw.c) while it came up and passed its selftest, otherwise to the CPU (soft.c). On the
 * V3D a frame is a list of draws, in the order they are called: the mesh's triangles, then every
 * layer and indicator as textured rectangles blended over it. The V3D turns the layers and, in
 * the vertices it is told of, the mesh; the CPU turns the finished frame instead, so the
 * vertices stay as they are. A frame the V3D refuses is drawn again by the CPU from the calls
 * kept; one it fails switches to the CPU for good, as the V3D is not to be trusted again until
 * the next boot. Textures are read as the CPU left them in memory, cleaned out of its cache. */
#include <string.h>
#include "asteroid.h"
#include "gpu/a3xx.h"
#include "gpu/soft.h"
#include "gpu/paint.h"
#include "gpu/vc4.h"
#include "gpu/vc4_draw.h"

#ifdef HOST_TEST
extern uintptr_t gpu_host_base;
#define PTR(addr) ((void *)(gpu_host_base + (addr)))
#else
#define PTR(addr) ((void *)(uintptr_t)(addr))
#endif

#define MAX_OPS   48
#define MAX_RECTS 256
#define MAX_TOLD  8
/* The V3D's textures are 4 KiB aligned. */
#define TEX_ALIGN 4096u
/* A mesh turned in pieces of this many vertices. */
#define TURN_VERTICES 192u
#define VERTEX_FLOATS 8u

static bool cpu, on_gpu, untouched, kept, blend;
/* Why the V3D cannot take the frame, or NULL. */
static const char *refusal;
static struct gpu_target target;
static float turn_c = 1.0f, turn_s;

static struct {
	uintptr_t from, to;
} turned[4];

static unsigned nturned;

/* The frame's calls, for the CPU to draw it from. */
enum {
	OP_BLEND,
	OP_TURN,
	OP_TRIANGLES,
	OP_PARTS,
	OP_ROUND
};

static struct op {
	uint8_t kind, ncomp[2];
	bool on;
	float cosine, sine, alpha;
	uint32_t addr, width, height, pitch, n_vertices, stride, nattrs;
	int x, y;
	uint16_t rect;
} ops[MAX_OPS];

static struct gpu_rect rects[MAX_RECTS];
static unsigned nops, nrects;
static const char *told[MAX_TOLD];
static unsigned ntold;

static void use_cpu(void)
{
	vc4_suspend();
	cpu = true;
	log_printf("gpu: composing on the CPU\n");
}

/* Once for each kind of frame. */
static void tell(const char *why)
{
	for (unsigned i = 0; i < ntold; i++)
		if (told[i] == why)
			return;
	if (ntold == ARRAY_SIZE(told))
		return;
	told[ntold++] = why;
	log_printf("gpu: a frame the V3D does not take, drawn by the CPU: %s\n", why);
}

static void decline(const char *why)
{
	if (!refusal)
		refusal = why;
}

/* --- the frame on the V3D */

static void begin(const struct gpu_target *t)
{
	target = *t;
	refusal = NULL;
	nturned = nops = nrects = 0;
	kept = true;
	blend = false;
	turn_c = 1.0f;
	turn_s = 0.0f;
	vc4_draw_begin(t);
}

static bool is_turned(uintptr_t p)
{
	for (unsigned i = 0; i < nturned; i++)
		if (p >= turned[i].from && p < turned[i].to)
			return true;
	return false;
}

/* A position in clip space, y up, turned clockwise about the centre. */
static void place(float *out, float x, float y)
{
	out[0] = x * turn_c + y * turn_s;
	out[1] = y * turn_c - x * turn_s;
}

/* The mesh's triangles: the vertices the frame turns are copied turned, the others as they are. */
static void triangles(uint32_t vbo_addr, unsigned stride, unsigned nattrs, const uint8_t *ncomp,
		      unsigned nverts)
{
	static float turned_vertices[TURN_VERTICES * VERTEX_FLOATS];

	if (nattrs != 2 || ncomp[0] != 4 || ncomp[1] != 4 || stride < 4 * VERTEX_FLOATS ||
	    (stride & 3)) {
		decline("triangles of another vertex layout");
		return;
	}
	const uint8_t *src = PTR(vbo_addr);
	nverts -= nverts % 3;
	if (!nturned || (turn_c == 1.0f && turn_s == 0.0f)) {
		if (!vc4_draw_triangles((const float *)(const void *)src, stride / 4, nverts,
					blend))
			decline("no room for the triangles");
		return;
	}
	for (unsigned at = 0; at < nverts; at += TURN_VERTICES) {
		unsigned n = nverts - at < TURN_VERTICES ? nverts - at : TURN_VERTICES;
		for (unsigned i = 0; i < n; i++) {
			const float *f = (const float *)(const void *)(src + (at + i) * stride);
			float *o = &turned_vertices[i * VERTEX_FLOATS];
			if (is_turned((uintptr_t)f))
				place(o, f[0], f[1]);
			else {
				o[0] = f[0];
				o[1] = f[1];
			}
			o[2] = 0.0f;
			o[3] = 1.0f;
			memcpy(o + 4, f + 4, 4 * sizeof *o);
		}
		if (!vc4_draw_triangles(turned_vertices, VERTEX_FLOATS, n, blend)) {
			decline("no room for the triangles");
			return;
		}
	}
}

/* The rows of the layer the parts touch, cleaned out of the CPU's cache for the V3D to read. */
static void clean_layer(uint32_t tex_addr, uint32_t height, uint32_t pitch,
			const struct gpu_rect *r, unsigned n)
{
	int y0 = (int)height, y1 = 0;
	for (unsigned i = 0; i < n; i++) {
		int a = r[i].y < 0 ? 0 : r[i].y, b = r[i].y + (int)r[i].height;
		if (b > (int)height)
			b = (int)height;
		if (a < b) {
			y0 = a < y0 ? a : y0;
			y1 = b > y1 ? b : y1;
		}
	}
	if (y0 < y1)
		dcache_clean_range((const uint8_t *)PTR(tex_addr) + (uint32_t)y0 * pitch,
				   (uint32_t)(y1 - y0) * pitch);
}

static void parts(uint32_t tex_addr, uint32_t width, uint32_t height, uint32_t pitch, int x, int y,
		  float alpha, const struct gpu_rect *r, unsigned n)
{
	if (alpha <= 0.0f || !n)
		return;
	if ((width & 3) || pitch != width * 4) {
		decline("a layer whose rows are not its width");
		return;
	}
	clean_layer(tex_addr, height, pitch, r, n);
	/* Always blended: soft.c draws layers premultiplied over what is there. */
	if (!vc4_draw_quads(tex_addr, width, height, x, y, alpha, true, r, n, turn_c, turn_s))
		decline("a texture the V3D cannot take");
}

/* --- the calls kept for the CPU */

static struct op *keep(uint8_t what)
{
	if (nops == MAX_OPS) {
		kept = false;
		return NULL;
	}
	ops[nops] = (struct op){ .kind = what };
	return &ops[nops++];
}

static void keep_layer(uint8_t what, uint32_t tex, uint32_t width, uint32_t height, uint32_t pitch,
		       int x, int y, float alpha, const struct gpu_rect *r, unsigned n)
{
	struct op *o = keep(what);
	if (!o || nrects + n > MAX_RECTS) {
		kept = false;
		return;
	}
	o->addr = tex;
	o->width = width;
	o->height = height;
	o->pitch = pitch;
	o->x = x;
	o->y = y;
	o->alpha = alpha;
	o->rect = (uint16_t)nrects;
	o->n_vertices = n;
	if (n)
		memcpy(&rects[nrects], r, n * sizeof *r);
	nrects += n;
}

/* The frame drawn again, by the CPU. */
static bool replay(void)
{
	soft_draw_begin(&target);
	soft_draw_turn(1.0f, 0.0f);
	for (unsigned i = 0; i < nops; i++) {
		const struct op *o = &ops[i];
		if (o->kind == OP_BLEND)
			soft_draw_blend(o->on);
		else if (o->kind == OP_TURN)
			soft_draw_turn(o->cosine, o->sine);
		else if (o->kind == OP_TRIANGLES)
			soft_draw_triangles(o->addr, o->stride, o->nattrs, o->ncomp, o->n_vertices);
		else if (o->kind == OP_PARTS)
			soft_draw_layer_parts(o->addr, o->width, o->height, o->pitch, o->x, o->y,
					      o->alpha, &rects[o->rect], o->n_vertices);
		else
			soft_draw_layer_round(o->addr, o->width, o->height, o->pitch, o->x, o->y,
					      o->alpha);
	}
	return soft_draw_end();
}

/* --- draw.h and a3xx.h */

/* At start and after sleep: on the V3D unless it has failed, or does not come up. */
bool gpu_init(void)
{
	if (!cpu) {
		if (vc4_init())
			vc4_draw_init();
		else
			use_cpu();
	}
	return cpu ? soft_init() : true;
}

bool gpu_selftest(void)
{
	if (!cpu && !vc4_draw_selftest())
		use_cpu();
	return cpu ? soft_selftest() : true;
}

void gpu_suspend(void)
{
	untouched = false;
	if (cpu)
		soft_suspend();
	else
		vc4_suspend();
}

bool gpu_reads_layers(void)
{
	return true;
}

bool gpu_ready(void)
{
	return !cpu && vc4_ready();
}

/* Every texture is one the V3D can read, which takes its address on a 4 KiB boundary. */
void *gpu_alloc(uint32_t size, uint32_t align)
{
	return soft_alloc(size, align < TEX_ALIGN ? TEX_ALIGN : align);
}

void gpu_draw_begin(const struct gpu_target *t)
{
	untouched = false;
	on_gpu = !cpu && vc4_ready();
	if (on_gpu)
		begin(t);
	else
		soft_draw_begin(t);
}

bool gpu_draw_program(struct gpu_shader *vs, struct gpu_shader *fs)
{
	return true;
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
}

void gpu_draw_blend(bool premultiplied_over)
{
	if (!on_gpu) {
		soft_draw_blend(premultiplied_over);
		return;
	}
	blend = premultiplied_over;
	struct op *o = keep(OP_BLEND);
	if (o)
		o->on = premultiplied_over;
}

void gpu_draw_turn(float c, float s)
{
	if (!on_gpu) {
		soft_draw_turn(c, s);
		return;
	}
	turn_c = c;
	turn_s = s;
	struct op *o = keep(OP_TURN);
	if (o) {
		o->cosine = c;
		o->sine = s;
	}
	/* Intermediate turns clip differently before vs after rotation; let soft.c draw them. */
	bool quarter = (c == 1.0f && s == 0.0f) || (c == -1.0f && s == 0.0f) ||
		       (c == 0.0f && s == 1.0f) || (c == 0.0f && s == -1.0f);
	if (!quarter)
		decline("an intermediate turn");
}

/* The vertices are turned as they are given to the V3D, and stay as they are for the CPU,
 * which turns the finished picture instead. */
void gpu_draw_turn_vertices(float *v, unsigned n, unsigned stride)
{
	if (!on_gpu)
		return;
	if (nturned == ARRAY_SIZE(turned)) {
		decline("more turned vertices than kept");
		return;
	}
	turned[nturned].from = (uintptr_t)v;
	turned[nturned++].to = (uintptr_t)(v + n * stride);
}

void gpu_draw_triangles(uint32_t vbo_addr, unsigned stride, unsigned nattrs,
			const uint8_t *attr_ncomp, unsigned nverts)
{
	if (!on_gpu) {
		soft_draw_triangles(vbo_addr, stride, nattrs, attr_ncomp, nverts);
		return;
	}
	struct op *o = keep(OP_TRIANGLES);
	if (o) {
		o->addr = vbo_addr;
		o->stride = stride;
		o->nattrs = nattrs;
		o->n_vertices = nverts;
		memcpy(o->ncomp, attr_ncomp, nattrs < 2 ? nattrs : 2);
	}
	if (!refusal)
		triangles(vbo_addr, stride, nattrs, attr_ncomp, nverts);
}

void gpu_draw_layer_parts(uint32_t tex_addr, uint32_t width, uint32_t height, uint32_t pitch_bytes,
			  int x, int y, float alpha, const struct gpu_rect *r, unsigned n)
{
	if (!on_gpu) {
		soft_draw_layer_parts(tex_addr, width, height, pitch_bytes, x, y, alpha, r, n);
		return;
	}
	keep_layer(OP_PARTS, tex_addr, width, height, pitch_bytes, x, y, alpha, r, n);
	if (!refusal)
		parts(tex_addr, width, height, pitch_bytes, x, y, alpha, r, n);
}

void gpu_draw_layer_at(uint32_t tex_addr, uint32_t width, uint32_t height, uint32_t pitch_bytes,
		       int x, int y, float alpha)
{
	struct gpu_rect whole = { 0, 0, width, height };
	gpu_draw_layer_parts(tex_addr, width, height, pitch_bytes, x, y, alpha, &whole, 1);
}

void gpu_draw_layer(uint32_t tex_addr, uint32_t width, uint32_t height, uint32_t pitch_bytes)
{
	gpu_draw_layer_at(tex_addr, width, height, pitch_bytes, 0, 0, 1.0f);
}

/* Not drawn by the V3D: the CPU draws the frame. */
void gpu_draw_layer_round(uint32_t tex_addr, uint32_t width, uint32_t height, uint32_t pitch_bytes,
			  int x, int y, float alpha)
{
	if (!on_gpu) {
		soft_draw_layer_round(tex_addr, width, height, pitch_bytes, x, y, alpha);
		return;
	}
	keep_layer(OP_ROUND, tex_addr, width, height, pitch_bytes, x, y, alpha, NULL, 0);
	decline("a round layer");
}

/* The CPU's cached lines of what the V3D draws into are written back and dropped, before the
 * V3D writes it, so that none is written over the picture later, and before the CPU reads the
 * picture. Written back as well after the frame, as the CPU may have drawn it. */
void gpu_draw_cpu_sync(void *buf, uint32_t bytes)
{
	if (cpu)
		soft_draw_cpu_sync(buf, bytes);
	else
		dcache_clean_invalidate_range(buf, bytes);
}

bool gpu_draw_untouched(void)
{
	return untouched;
}

void gpu_draw_submit(void)
{
}

bool gpu_draw_wait(void)
{
	return true;
}

/* The V3D runs the frame and gpu_draw_end waits for it. A frame it was not given, or has
 * refused, is drawn by the CPU, which leaves the V3D on; one it fails is too, and the V3D is
 * then off for good. What the CPU cannot draw again is lost, and frame.c draws without the
 * compositor from then on. */
bool gpu_draw_end(void)
{
	if (!on_gpu)
		return soft_draw_end();
	on_gpu = false;
	if (refusal || vc4_draw_refused()) {
		tell(refusal ? refusal : "a frame beyond the V3D's lists");
	} else if (vc4_draw_end()) {
		untouched = true;
		return true;
	} else {
		log_printf("gpu: the V3D failed a frame\n");
		use_cpu();
	}
	if (kept && replay())
		return true;
	log_printf("gpu: a frame lost; the V3D stays off\n");
	vc4_suspend();
	return false;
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
	(void)layer;
	(void)b;
	return false;
}
