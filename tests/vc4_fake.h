/* A fake V3D for the host tests of vc4_draw.c and vc4_compose.c: it bins, renders and runs the
 * QPU shaders as the hardware is documented to, over a pool of memory standing in for GPU_BASE. */
#ifndef VC4_FAKE_H
#define VC4_FAKE_H
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpu/vc4.c"
#include "gpu/vc4_draw.c"
#include "gpu/soft.h"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

uint8_t *vc4_host_pool;
uintptr_t gpu_host_base;

static uint32_t fake_ident = 0x02443356u;
static uint32_t regs[0x1000 / 4], now, binned_lists, rendered_lists;
static bool v3d_clock;
static char lastlog[256];

uint32_t time_us(void)
{
	return now += 10;
}

void delay_us(uint32_t us)
{
	now += us;
}

void wdt_feed(void)
{
}

void log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(lastlog, sizeof lastlog, fmt, ap);
	va_end(ap);
}

void dsb(void)
{
}

void dmb(void)
{
}

void ccu_unlock(uint32_t ccu)
{
}

void ccu_lock(uint32_t ccu)
{
}

bool ccu_gate(uint32_t ccu, uint32_t reg_off, uint32_t en_bit, uint32_t stpr_bit, bool on)
{
	v3d_clock = on;
	return true;
}

bool ccu_policy_mask(uint32_t ccu, uint32_t mask_off, uint32_t bit, bool on)
{
	return true;
}

void irq_attach(unsigned id, void (*fn)(void))
{
	(void)id;
	(void)fn;
}

void irq_unmask(unsigned id)
{
	(void)id;
}

void irq_mask(unsigned id)
{
	(void)id;
}

uint32_t irq_save(void)
{
	return 0;
}

void irq_restore(uint32_t flags)
{
	(void)flags;
}

bool pwrmgr_mm_v3d(bool on)
{
	return true;
}

void rst_pulse(uint32_t rst_base, uint32_t reg_off, uint32_t bit, uint32_t hold_us)
{
}

/* What the CPU's turn of a finished frame does: nothing, or a quarter turn clockwise. */
static bool rotate_quarter;

void rotation_buffer(uint32_t *buf, uint32_t stride)
{
	static uint32_t upright[256 * 256];

	if (!rotate_quarter || stride > 256)
		return;
	memcpy(upright, buf, stride * stride * 4);
	for (uint32_t y = 0; y < stride; y++)
		for (uint32_t x = 0; x < stride; x++)
			buf[y * stride + x] = upright[(stride - 1 - x) * stride + y];
}

static bool in_pool(uint32_t pa, uint32_t n)
{
	return pa >= GPU_BASE && pa - GPU_BASE <= GPU_SIZE && n <= GPU_SIZE - (pa - GPU_BASE);
}

static void *at(uint32_t pa)
{
	return vc4_host_pool + (pa - GPU_BASE);
}

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t rd16(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static float as_float(uint32_t u)
{
	float f;
	memcpy(&f, &u, 4);
	return f;
}

static uint32_t as_bits(float f)
{
	uint32_t u;
	memcpy(&u, &f, 4);
	return u;
}

/* An instruction's fields, at the positions of vc4_qpu_defines.h. */
struct qpu {
	unsigned sig, unpack, pm, pack, cond_add, cond_mul, sf, ws, waddr_add, waddr_mul, op_mul,
		op_add, raddr_a, raddr_b, add_a, add_b, mul_a, mul_b;
};

static struct qpu decode(uint64_t in)
{
	return (struct qpu){
		.sig = in >> 60 & 15,
		.unpack = in >> 57 & 7,
		.pm = in >> 56 & 1,
		.pack = in >> 52 & 15,
		.cond_add = in >> 49 & 7,
		.cond_mul = in >> 46 & 7,
		.sf = in >> 45 & 1,
		.ws = in >> 44 & 1,
		.waddr_add = in >> 38 & 63,
		.waddr_mul = in >> 32 & 63,
		.op_mul = in >> 29 & 7,
		.op_add = in >> 24 & 31,
		.raddr_a = in >> 18 & 63,
		.raddr_b = in >> 12 & 63,
		.add_a = in >> 9 & 7,
		.add_b = in >> 6 & 7,
		.mul_a = in >> 3 & 7,
		.mul_b = in & 7,
	};
}

enum {
	SIG_NONE = 1,
	SIG_END = 3,
	SIG_WAIT = 4,
	SIG_UNLOCK = 5,
	SIG_COLOR_LOAD = 8,
	SIG_TMU0 = 10,
	SIG_IMM = 13,
	R_UNIF = 32,
	R_VARY = 35,
	R_NOP = 39,
	W_NOP = 39,
	W_TLB_Z = 44,
	W_TLB_COLOR_MS = 45,
	W_TLB_COLOR = 46,
	W_VPM = 48,
	W_VPM_ADDR = 50,
	W_SFU = 52,
	W_TMU0_S = 56,
	W_TMU0_T = 57,
	W_TMU1_B = 63,
};

/* The fake V3D. */

struct draw {
	uint8_t record[NV_RECORD_BYTES];
	uint32_t count, first;
};

static struct {
	uint32_t tile_alloc, tile_alloc_size, tsda, tiles_x, tiles_y, flags, list_format;
	uint32_t clip[4], config[3];
	struct draw draws[512];
	unsigned ndraws;
	bool semaphore;
} bin;

/* A fragment's shader, run for one pixel: vary are its varyings, base their values at the first
 * vertex, px its pixel in the tile buffer. */
static bool run_fs(uint32_t code_pa, uint32_t unif_pa, unsigned nunif, unsigned nvary,
		   const float *vary, const float *base, uint32_t *px)
{
	uint32_t acc[6] = { 0 }, ra[32] = { 0 }, rb[32] = { 0 };
	uint32_t tmu_p0 = 0, tmu_t = 0, tmu_result = 0;
	unsigned next_vary = 0, next_unif = 0;
	bool tmu_has_t = false, tmu_has_p0 = false, tmu_ready = false;
	bool locked = false, drawn = false, unlocked = false;
	int end = -1;

	if ((code_pa & 7) || !in_pool(code_pa, 64 * 8) || !in_pool(unif_pa, nunif * 4))
		return false;
	const uint8_t *code = at(code_pa);
	const uint8_t *unif = at(unif_pa);
	for (int ip = 0; ip < 64; ip++) {
		uint64_t word = (uint64_t)rd32(code + ip * 8) | (uint64_t)rd32(code + ip * 8 + 4)
									<< 32;
		struct qpu q = decode(word);
		uint32_t va = 0, vb = 0, r4 = acc[4], r5 = acc[5];
		bool r4_new = false, r5_new = false;

#define POP_UNIF() (next_unif < nunif ? rd32(unif + 4 * next_unif++) : (fail = true, 0))
		bool fail = false;
		if (q.raddr_a < 32)
			va = ra[q.raddr_a];
		else if (q.raddr_a == R_UNIF)
			va = POP_UNIF();
		else if (q.raddr_a == R_VARY) {
			if (next_vary >= nvary)
				return false;
			va = as_bits(vary[next_vary] - base[next_vary]);
			r5 = as_bits(base[next_vary++]);
			r5_new = true;
		} else if (q.raddr_a != R_NOP)
			return false;
		if (q.sig == SIG_IMM) {
			if (q.raddr_b < 16)
				vb = q.raddr_b;
			else if (q.raddr_b < 32)
				vb = (uint32_t)((int)q.raddr_b - 32);
			else if (q.raddr_b < 40)
				vb = as_bits((float)(1u << (q.raddr_b - 32)));
			else if (q.raddr_b < 48)
				vb = as_bits(1.0f / (float)(1u << (48 - q.raddr_b)));
			else
				return false;
		} else if (q.raddr_b < 32)
			vb = rb[q.raddr_b];
		else if (q.raddr_b == R_UNIF)
			vb = POP_UNIF();
		else if (q.raddr_b == R_VARY) {
			if (next_vary >= nvary || r5_new)
				return false;
			vb = as_bits(vary[next_vary] - base[next_vary]);
			r5 = as_bits(base[next_vary++]);
			r5_new = true;
		} else if (q.raddr_b != R_NOP)
			return false;
		if (fail)
			return false;

		uint32_t in[8];
		for (int m = 0; m < 6; m++)
			in[m] = acc[m];
		if (q.pm && q.unpack) {
			uint32_t b = q.unpack >= 4 ? acc[4] >> (8 * (q.unpack - 4)) & 0xff :
						     acc[4] >> 24;
			if (q.unpack >= 4)
				in[4] = as_bits((float)b / 255.0f);
			else if (q.unpack == 3)
				in[4] = b * 0x01010101u;
			else
				return false;
		}
		in[6] = va;
		in[7] = vb;

		uint32_t a = in[q.add_a], b = in[q.add_b], add = 0;
		switch (q.op_add) {
		case 0:
			break;
		case 1:
			add = as_bits(as_float(a) + as_float(b));
			break;
		case 2:
			add = as_bits(as_float(a) - as_float(b));
			break;
		case 21:
			add = a | b;
			break;
		case 30:
			for (int k = 0; k < 32; k += 8) {
				uint32_t s = (a >> k & 0xff) + (b >> k & 0xff);
				add |= (s > 255 ? 255 : s) << k;
			}
			break;
		default:
			return false;
		}
		a = in[q.mul_a];
		b = in[q.mul_b];
		uint32_t mul = 0;
		switch (q.op_mul) {
		case 0:
			break;
		case 1:
			mul = as_bits(as_float(a) * as_float(b));
			break;
		case 3:
			for (int k = 0; k < 32; k += 8) {
				uint32_t p = (a >> k & 0xff) * (b >> k & 0xff) + 128;
				mul |= ((p + (p >> 8)) >> 8) << k;
			}
			break;
		case 4:
			for (int k = 0; k < 32; k += 8) {
				uint32_t x = a >> k & 0xff, y = b >> k & 0xff;
				mul |= (x < y ? x : y) << k;
			}
			break;
		default:
			return false;
		}
		uint32_t mul_mask = ~0u;
		if (q.pm && q.pack) {
			float f = as_float(mul);
			uint32_t c = f >= 1.0f ? 255 : f > 0.0f ? (uint32_t)(f * 255.0f + 0.5f) : 0;
			if (q.pack == 3)
				mul = c * 0x01010101u;
			else if (q.pack >= 4) {
				mul_mask = 0xffu << (8 * (q.pack - 4));
				mul = c << (8 * (q.pack - 4));
			} else
				return false;
		} else if (q.pack || (!q.pm && q.unpack))
			return false;
		if ((q.waddr_add != W_NOP && q.cond_add != 1) ||
		    (q.waddr_mul != W_NOP && q.cond_mul != 1))
			return false;

		struct {
			unsigned w;
			bool file_b;
			uint32_t v, mask;
		} wr[2] = { { q.waddr_add, q.ws, add, ~0u },
			    { q.waddr_mul, !q.ws, mul, mul_mask } };

		for (int k = 0; k < 2; k++) {
			unsigned w = wr[k].w;
			uint32_t v = wr[k].v, m = wr[k].mask;
			if (w < 32) {
				uint32_t *r = wr[k].file_b ? &rb[w] : &ra[w];
				*r = (*r & ~m) | (v & m);
			} else if (w >= 32 && w <= 35)
				acc[w - 32] = (acc[w - 32] & ~m) | (v & m);
			else if (w == W_TLB_COLOR) {
				if (!locked || m != ~0u)
					return false;
				*px = v;
				drawn = true;
			} else if (w == W_TMU0_T) {
				if (next_unif >= nunif)
					return false;
				tmu_p0 = rd32(unif + 4 * next_unif++);
				tmu_t = v;
				tmu_has_t = tmu_has_p0 = true;
			} else if (w == W_TMU0_S) {
				if (!tmu_has_t || !tmu_has_p0 || next_unif >= nunif)
					return false;
				uint32_t p1 = rd32(unif + 4 * next_unif++);
				uint32_t type = (p1 >> 31) << 4 | (tmu_p0 >> 4 & 15);
				uint32_t w_tex = p1 >> 8 & 0x7ff, h_tex = p1 >> 20 & 0x7ff;
				w_tex = w_tex ? w_tex : 2048;
				h_tex = h_tex ? h_tex : 2048;
				if (type != 16 || (tmu_p0 & 0xfff & ~0xf0u) || (p1 & 0xff) != 0x95)
					return false;
				int ix = (int)floorf(as_float(v) * (float)w_tex);
				int iy = (int)floorf(as_float(tmu_t) * (float)h_tex);
				ix = ix < 0 ? 0 : ix >= (int)w_tex ? (int)w_tex - 1 : ix;
				iy = iy < 0 ? 0 : iy >= (int)h_tex ? (int)h_tex - 1 : iy;
				uint32_t texel = (tmu_p0 & 0xfffff000u) +
						 ((uint32_t)iy * w_tex + (uint32_t)ix) * 4;
				if (!in_pool(texel, 4))
					return false;
				tmu_result = rd32(at(texel));
				tmu_ready = true;
				tmu_has_t = tmu_has_p0 = false;
			} else if (w != W_NOP)
				return false;
		}

		switch (q.sig) {
		case SIG_NONE:
		case SIG_IMM:
			break;
		case SIG_END:
			end = ip + 2;
			break;
		case SIG_WAIT:
			locked = true;
			break;
		case SIG_UNLOCK:
			if (ip != end)
				return false;
			unlocked = true;
			break;
		case SIG_COLOR_LOAD:
			locked = true;
			r4 = *px;
			r4_new = true;
			break;
		case SIG_TMU0:
			if (!tmu_ready)
				return false;
			r4 = tmu_result;
			r4_new = true;
			tmu_ready = false;
			break;
		default:
			return false;
		}
		if (r4_new)
			acc[4] = r4;
		if (r5_new)
			acc[5] = r5;
		if (ip == end)
			return drawn && unlocked && next_vary == nvary && next_unif == nunif;
#undef POP_UNIF
	}
	return false;
}

static float edge(const float *a, const float *b, float x, float y)
{
	return (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]);
}

/* Whether a pixel centre at distance e (positive inside) from edge a-b of a triangle of the
 * given orientation is drawn: on the edge it goes to the triangle on the edge's right, or
 * below a level edge, so that one of two triangles sharing an edge draws it. */
static bool covers(const float *a, const float *b, float sign, float e)
{
	float dx = -sign * (b[1] - a[1]), dy = sign * (b[0] - a[0]);
	return e > 0.0f || (e == 0.0f && (dx > 0.0f || (dx == 0.0f && dy > 0.0f)));
}

/* The binned draws for tile (tx, ty), into its buffer: a pixel is drawn when its centre is
 * inside a triangle. */
static bool raster(uint32_t *tile, uint32_t tx, uint32_t ty, uint32_t w, uint32_t h)
{
	for (unsigned d = 0; d < bin.ndraws; d++) {
		const uint8_t *r = bin.draws[d].record;
		uint32_t flags = r[0], stride = r[1], nunif = r[2], nvary = r[3];
		uint32_t code = rd32(r + 4), unif = rd32(r + 8), verts = rd32(r + 12);
		if (flags != NV_SINGLE_THREAD || nvary > 8 || stride != 12 + 4 * nvary)
			return false;
		for (uint32_t t = 0; t + 3 <= bin.draws[d].count; t += 3) {
			float p[3][2], v[3][8];
			for (int k = 0; k < 3; k++) {
				uint32_t pa =
					verts + (bin.draws[d].first + t + (uint32_t)k) * stride;
				if (!in_pool(pa, stride))
					return false;
				const uint8_t *src = at(pa);
				p[k][0] = (float)(int16_t)rd16(src) / 16.0f;
				p[k][1] = (float)(int16_t)rd16(src + 2) / 16.0f;
				if (as_float(rd32(src + 4)) != 0.0f ||
				    as_float(rd32(src + 8)) != 1.0f)
					return false;
				for (uint32_t j = 0; j < nvary; j++)
					v[k][j] = as_float(rd32(src + 12 + 4 * j));
			}
			float area = edge(p[0], p[1], p[2][0], p[2][1]);
			if (area == 0.0f)
				continue;
			float sign = area > 0.0f ? 1.0f : -1.0f;
			for (uint32_t y = ty * 64; y < ty * 64 + 64 && y < h; y++) {
				for (uint32_t x = tx * 64; x < tx * 64 + 64 && x < w; x++) {
					float cx = (float)x + 0.5f, cy = (float)y + 0.5f;
					float e0 = edge(p[1], p[2], cx, cy) * sign;
					float e1 = edge(p[2], p[0], cx, cy) * sign;
					float e2 = edge(p[0], p[1], cx, cy) * sign;
					if (!covers(p[1], p[2], sign, e0) ||
					    !covers(p[2], p[0], sign, e1) ||
					    !covers(p[0], p[1], sign, e2))
						continue;
					float b0 = e0 / (area * sign), b1 = e1 / (area * sign),
					      b2 = e2 / (area * sign);
					float vary[8];
					for (uint32_t j = 0; j < nvary; j++)
						vary[j] =
							b0 * v[0][j] + b1 * v[1][j] + b2 * v[2][j];
					if (!run_fs(code, unif, nunif, nvary, vary, v[0],
						    &tile[(y - ty * 64) * 64 + (x - tx * 64)]))
						return false;
				}
			}
		}
	}
	return true;
}

static bool bin_list(uint32_t ca, uint32_t ea)
{
	const uint8_t *p = at(ca), *end = at(ea);
	uint32_t record = 0;
	bool configured = false, started = false, flushed = false;

	memset(&bin, 0, sizeof bin);
	binned_lists++;
	while (p < end) {
		switch (*p) {
		case VC4_PACKET_TILE_BINNING_MODE_CONFIG:
			if (configured)
				return false;
			bin.tile_alloc = rd32(p + 1);
			bin.tile_alloc_size = rd32(p + 5);
			bin.tsda = rd32(p + 9);
			bin.tiles_x = p[13];
			bin.tiles_y = p[14];
			bin.flags = p[15];
			if (!in_pool(bin.tile_alloc, bin.tile_alloc_size) || (bin.tsda & 15) ||
			    !in_pool(bin.tsda, bin.tiles_x * bin.tiles_y * 48))
				return false;
			configured = true;
			p += 16;
			break;
		case VC4_PACKET_START_TILE_BINNING:
			if (!configured || started)
				return false;
			started = true;
			p++;
			break;
		case VC4_PACKET_PRIMITIVE_LIST_FORMAT:
			bin.list_format = p[1];
			p += 2;
			break;
		case VC4_PACKET_CLIP_WINDOW:
			for (int i = 0; i < 4; i++)
				bin.clip[i] = rd16(p + 1 + 2 * i);
			p += 9;
			break;
		case VC4_PACKET_VIEWPORT_OFFSET:
			if (rd32(p + 1))
				return false;
			p += 5;
			break;
		case VC4_PACKET_CONFIGURATION_BITS:
			memcpy(bin.config, (uint32_t[]){ p[1], p[2], p[3] }, sizeof bin.config);
			p += 4;
			break;
		case VC4_PACKET_NV_SHADER_STATE:
			record = rd32(p + 1);
			if ((record & 15) || !in_pool(record, NV_RECORD_BYTES))
				return false;
			p += 5;
			break;
		case VC4_PACKET_GL_ARRAY_PRIMITIVE:
			if (!started || !record || p[1] != 4 || bin.ndraws == ARRAY_SIZE(bin.draws))
				return false;
			memcpy(bin.draws[bin.ndraws].record, at(record), NV_RECORD_BYTES);
			bin.draws[bin.ndraws].count = rd32(p + 2);
			bin.draws[bin.ndraws++].first = rd32(p + 6);
			p += 10;
			break;
		case VC4_PACKET_INCREMENT_SEMAPHORE:
			if (end - p != 2)
				return false;
			bin.semaphore = true;
			p++;
			break;
		case VC4_PACKET_FLUSH:
			if (end - p != 1 || !bin.semaphore)
				return false;
			flushed = true;
			p++;
			break;
		default:
			return false;
		}
	}
	return flushed;
}

static bool render_list(uint32_t ca, uint32_t ea)
{
	static uint32_t tile[64 * 64];
	const uint8_t *p = at(ca), *end = at(ea);
	uint32_t clear = 0, target = 0, w = 0, h = 0, tx = 0, ty = 0;
	bool configured = false, eof = false, waited = false;

	rendered_lists++;
	while (p < end && !eof) {
		switch (*p) {
		case VC4_PACKET_CLEAR_COLORS:
			clear = rd32(p + 1);
			p += 14;
			break;
		case VC4_PACKET_STORE_TILE_BUFFER_GENERAL:
			if (rd16(p + 1) != VC4_STORE_NONE)
				return false;
			for (int i = 0; i < 64 * 64; i++)
				tile[i] = clear;
			p += 7;
			break;
		case VC4_PACKET_TILE_RENDERING_MODE_CONFIG:
			target = rd32(p + 1);
			w = rd16(p + 5);
			h = rd16(p + 7);
			if (rd16(p + 9) != VC4_CONFIG_LINEAR_RGBA8888 ||
			    !in_pool(target, w * h * 4))
				return false;
			configured = true;
			p += 11;
			break;
		case VC4_PACKET_TILE_COORDINATES:
			tx = p[1];
			ty = p[2];
			p += 3;
			break;
		case VC4_PACKET_WAIT_ON_SEMAPHORE:
			if (!bin.semaphore || waited)
				return false;
			waited = true;
			p++;
			break;
		case VC4_PACKET_BRANCH_TO_SUB_LIST:
			if (!waited || tx >= bin.tiles_x || ty >= bin.tiles_y ||
			    rd32(p + 1) != bin.tile_alloc + (ty * bin.tiles_x + tx) * 32 ||
			    !raster(tile, tx, ty, w, h))
				return false;
			p += 5;
			break;
		case VC4_PACKET_STORE_MS_TILE_BUFFER:
		case VC4_PACKET_STORE_MS_TILE_BUFFER_AND_EOF: {
			uint32_t *px = at(target);
			if (!configured)
				return false;
			for (uint32_t y = ty * 64; y < (ty + 1) * 64 && y < h; y++)
				for (uint32_t x = tx * 64; x < (tx + 1) * 64 && x < w; x++)
					px[y * w + x] = tile[(y - ty * 64) * 64 + (x - tx * 64)];
			for (int i = 0; i < 64 * 64; i++)
				tile[i] = clear;
			eof = *p == VC4_PACKET_STORE_MS_TILE_BUFFER_AND_EOF;
			p++;
			break;
		}
		default:
			return false;
		}
	}
	return eof && p == end;
}

#define REG(r) regs[((r) - V3D_BASE) / 4]

uint32_t readl(uint32_t a)
{
	if (a == V3D_IDENT0)
		return fake_ident;
	if (a >= V3D_BASE && a < V3D_BASE + 0x1000)
		return regs[(a - V3D_BASE) / 4];
	if (a == MM_SWITCH_AXI_GATE)
		return GATE_RUNNING;
	if (a == MM_CCU_BASE + MM_V3D_GATE)
		return v3d_clock ? GATE_RUNNING : 0;
	return 0;
}

void writel(uint32_t v, uint32_t a)
{
	if (a < V3D_BASE || a >= V3D_BASE + 0x1000)
		return;
	CHECK(v3d_clock);
	if (a == V3D_INTCTL) {
		REG(a) &= ~v;
		return;
	}
	REG(a) = v;
	if (a == V3D_CT0EA && v != REG(V3D_CT0CA))
		REG(V3D_INTCTL) |= bin_list(REG(V3D_CT0CA), v) ? V3D_INT_FLDONE : V3D_INT_OUTOMEM;
	if (a == V3D_CT1EA && v != REG(V3D_CT1CA))
		REG(V3D_INTCTL) |= render_list(REG(V3D_CT1CA), v) ? V3D_INT_FRDONE :
								    V3D_INT_OUTOMEM;
}

/* Test memory in the scratch past the self-test's target. */
#define SIZE       128
#define VC4_FRAME  (VC4_SCRATCH_OFF)
#define SOFT_FRAME (VC4_SCRATCH_OFF + 0x10000)
#define VBO        (VC4_SCRATCH_OFF + 0x20000)
#define TEXTURE    (VC4_SCRATCH_OFF + 0x30000)
#define TEX        64

static uint32_t *frame_px(uint32_t off)
{
	return vc4_ptr(off);
}

static struct gpu_target target_at(uint32_t off, uint32_t size)
{
	return (struct gpu_target){ vc4_pa(off), size, size, size * 4, false };
}

static void fill_texture(void)
{
	uint32_t *tex = vc4_ptr(TEXTURE);
	for (int y = 0; y < TEX; y++)
		for (int x = 0; x < TEX; x++) {
			uint32_t a = (uint32_t)(x * 4 + y) & 0xff;
			tex[y * TEX + x] = a << 24 | (a / 2) << 16 | (a * (uint32_t)x / 64) << 8 |
					   (a * (uint32_t)y / 64);
		}
}

static uint32_t rnd(void)
{
	static uint32_t s = 12345;
	s = s * 1664525u + 1013904223u;
	return s >> 8;
}

static float frnd(void)
{
	return (float)(rnd() & 0xffff) / 65535.0f;
}

/* Pixels whose colours differ by more than slack in a channel. */
static unsigned differing(uint32_t slack)
{
	const uint32_t *a = frame_px(VC4_FRAME), *b = frame_px(SOFT_FRAME);
	unsigned n = 0;
	for (int i = 0; i < SIZE * SIZE; i++)
		for (int c = 0; c < 24; c += 8) {
			int d = (int)(a[i] >> c & 0xff) - (int)(b[i] >> c & 0xff);
			if (d > (int)slack || -d > (int)slack) {
				n++;
				break;
			}
		}
	return n;
}

#define GRID 9

/* A jittered grid of triangles, each its own colour (premultiplied, half transparent when
 * blended), with junk colours on the other two vertices. */
static unsigned mesh(float *vbo, bool translucent)
{
	float gx[GRID][GRID], gy[GRID][GRID];
	unsigned n = 0;
	for (int j = 0; j < GRID; j++)
		for (int i = 0; i < GRID; i++) {
			float jx = (i == 0 || i == GRID - 1) ? 0 : (frnd() - 0.5f) * 0.15f;
			float jy = (j == 0 || j == GRID - 1) ? 0 : (frnd() - 0.5f) * 0.15f;
			gx[j][i] = -1.0f + 2.0f * (float)i / (GRID - 1) + jx;
			gy[j][i] = 1.0f - 2.0f * (float)j / (GRID - 1) + jy;
		}
	for (int j = 0; j + 1 < GRID; j++)
		for (int i = 0; i + 1 < GRID; i++)
			for (int half = 0; half < 2; half++) {
				int c[3][2] = { { i, j },
						{ i + 1, half ? j + 1 : j },
						{ half ? i : i + 1, j + 1 } };
				float a = translucent ? 0.2f + 0.6f * frnd() : 1.0f;
				for (int k = 0; k < 3; k++) {
					float *f = vbo + n++ * 8;
					f[0] = gx[c[k][1]][c[k][0]];
					f[1] = gy[c[k][1]][c[k][0]];
					f[2] = 0.0f;
					f[3] = 1.0f;
					for (int ch = 0; ch < 3; ch++)
						f[4 + ch] = k ? 7.0f : frnd() * a;
					f[7] = k ? -3.0f : a;
				}
			}
	return n;
}

#endif
