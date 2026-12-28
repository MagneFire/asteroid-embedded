/* The replayed scene of sgx_draw.h. Where a client of the vendor's
 * driver would call into its kernel driver, this does what that driver
 * does (sgxutils.c, sgxkick.c): the page directory in the render
 * context, the sync counters, the shared part of each TA command and
 * the command that tells the microkernel about it. */
#include <string.h>
#include "asteroid.h"
#include "sgx.h"
#include "sgx_image.h"
#include "sgx_draw.h"
#include "sgx_scene_data.h"

#define WAIT_US   1000000u
#define CCB_SIZE  0x10000u
#define CMD_SIZE  0x540u
#define CMD_BYTES 0x518u

#define CMD_FLAGS_A     0x004
#define CMD_FLAGS_B     0x01c
#define CMD_RTDATA      0x058
#define CMD_END         0x4e0
#define CMD_STREAM      0x4e4
#define CMD_REGIONS     0x4ec
#define CMD_SHARED      0x064
#define SH_FLAGS        0x000
#define SH_TA_COUNT     0x004
#define SH_3D_COUNT     0x008
#define SH_TA3D_PENDING 0x034
#define SH_TA3D_DONE    0x038
#define SH_SRC_COUNT    0x044
#define SH_TA_STATUS    0x348
#define SH_3D_STATUS    0x448
#define SH_READY        1u

enum {
	WRITE_PENDING,
	WRITE_DONE,
	READ_PENDING,
	READ_DONE,
	READ2_PENDING,
	READ2_DONE
};

#define DETAILS_REGS    0x00
#define DETAILS_REGIONS 0x18
#define DETAILS_DATASET 0x90
#define DETAILS_RTDATA  0x94
/* Unknown, and cleared by the vendor's driver at every new scene. */
#define DETAILS_SCENE 0xc8

#define END_BYTES            (7 * 4)
#define TEX_PROGRAM_ADDR     10
#define TEX_PROGRAM_SAMPLING 2
#define TEX_PROGRAM_SIZE     3
/* A texture of rows, sampled as the driver samples its own surface. */
#define ROWS_STRIDE 0x80020000
#define ROWS_SIZE   0xe0000000
#define ALPHA_WORD  9

static const uint32_t rtdata[2] = { SGX_SCENE_RTDATA0, SGX_SCENE_RTDATA1 };
static const uint32_t regions[2] = { SGX_SCENE_REGIONS0, SGX_SCENE_REGIONS1 };

static struct sgx_mem *mem;
static bool ready, stuck, refused, inval, colour_code, busy, last_ok;
static uint8_t rows_format = 0x0d;
static uint32_t gen, ccb_at, kicks, scenes, rt_index, target, cache, launches, verts_used,
	rendering, last_scene, render_t0;

static struct {
	uint32_t phys, size, gpu;
} maps[4];

static unsigned nmaps;
static char failure[160];

/* Where the frame being written has got to in each ring, and the end
 * of the last item each holds. */
static uint32_t vdm_at, pv_at, pv_end, mt_at, pp_at, pp_end, pc_at;

static volatile uint32_t *word(uint32_t addr)
{
	return sgx_ptr(mem, addr);
}

static void put(uint32_t addr, const uint32_t *w, unsigned n)
{
	volatile uint32_t *p = word(addr);
	for (unsigned i = 0; i < n; i++)
		p[i] = w[i];
}

static void put_runs(void)
{
	for (unsigned i = 0; i < SGX_SCENE_RUNS; i++) {
		const struct sgx_scene_run *r = &sgx_scene_runs[i];
		for (unsigned t = 0; t < r->times; t++)
			put(r->addr + t * r->step, &sgx_scene_words[r->data], r->words);
	}
}

static void put_tables(void)
{
	volatile uint32_t *links = word(SGX_SCENE_PB_LINKS);
	for (uint32_t i = 0; i < SGX_SCENE_PB_PAGES; i++) {
		uint32_t id = SGX_SCENE_PB_FIRST_PAGE + i;
		uint32_t prev = i ? id - 1 : 0xffff,
			 next = i + 1 < SGX_SCENE_PB_PAGES ? id + 1 : 0xffff;
		links[id] = next | prev << 16;
	}
	volatile uint32_t *ix = word(SGX_SCENE_INDICES);
	for (uint32_t i = 0; i < SGX_SCENE_INDEX_TABLE; i += 2)
		ix[i / 2] = i | (i + 1) << 16;
}

/* Ready for frames, and on the GPU memory as it is now. */
static bool current(void)
{
	return ready && gen == sgx_get_generation();
}

static void forget(void)
{
	ready = stuck = colour_code = busy = last_ok = false;
	ccb_at = kicks = scenes = rt_index = target = cache = launches = verts_used = rendering =
		last_scene = 0;
	nmaps = 0;
	failure[0] = 0;
	gen = sgx_get_generation();
}

bool sgx_draw_setup(void)
{
	if (current())
		return true;
	if (!sgx_is_running() || !(mem = sgx_get_memory()))
		return false;
	if (gen != sgx_get_generation())
		forget();
	if (stuck)
		return false;
	/* What is allocated stays: a failed setup is not tried again. */
	stuck = true;
	for (unsigned i = 0; i < SGX_SCENE_ALLOCS; i++) {
		const struct sgx_scene_alloc *a = &sgx_scene_allocs[i];
		uint32_t addr = sgx_alloc(mem, a->heap, a->size, a->align, a->flags);
		if (addr != a->addr) {
			log_printf("sgx: scene allocation %u at %08lx, recorded at %08lx\n", i,
				   addr, a->addr);
			return false;
		}
	}
	put_runs();
	put_tables();
	*word(SGX_SCENE_HW_CONTEXT + SGX_SCENE_PD_OFFSET) = mem->phys;
	cache = SGX_CACHE_INVAL_PT | SGX_CACHE_INVAL_PD;
	stuck = false;
	ready = true;
	sgx_draw_target(SGX_SCENE_PBUFFER);
	return true;
}

uint32_t sgx_draw_map(uint32_t phys, uint32_t size)
{
	if (!current() || !size || (phys | size) & (SGX_PAGE - 1))
		return 0;
	for (unsigned i = 0; i < nmaps; i++)
		if (phys >= maps[i].phys && phys - maps[i].phys + size <= maps[i].size)
			return maps[i].gpu + phys - maps[i].phys;
	if (nmaps == ARRAY_SIZE(maps))
		return 0;
	uint32_t gpu = sgx_map(mem, SGX_HEAP_GENERAL, phys, size,
			       SGX_MEM_READ | SGX_MEM_WRITE | SGX_MEM_NO_SYNC);
	if (!gpu)
		return 0;
	maps[nmaps].phys = phys;
	maps[nmaps].size = size;
	maps[nmaps++].gpu = gpu;
	cache |= SGX_CACHE_INVAL_PT | SGX_CACHE_INVAL_PD;
	return gpu;
}

uint32_t sgx_draw_alloc(uint32_t size, void **cpu)
{
	if (!current())
		return 0;
	uint32_t gpu = sgx_alloc(mem, SGX_HEAP_GENERAL, size, SGX_PAGE,
				 SGX_MEM_READ | SGX_MEM_WRITE | SGX_MEM_NO_SYNC);
	if (gpu) {
		*cpu = sgx_ptr(mem, gpu);
		cache |= SGX_CACHE_INVAL_PT | SGX_CACHE_INVAL_PD;
	}
	return gpu;
}

void *sgx_draw_vertices(uint32_t bytes, uint32_t *gpu)
{
	bytes = (bytes + 15) & ~15u;
	if (!current() || bytes > SGX_SCENE_VERTICES_SIZE - verts_used)
		return NULL;
	*gpu = SGX_SCENE_VERTICES + verts_used;
	verts_used += bytes;
	return sgx_ptr(mem, *gpu);
}

void sgx_draw_discard(void)
{
	verts_used = 0;
}

void sgx_draw_inval_data_set_enabled(bool enabled)
{
	inval = enabled;
}

bool sgx_draw_inval_data_is_enabled(void)
{
	return inval;
}

void sgx_draw_rows_format(uint8_t format)
{
	rows_format = format;
}

void sgx_draw_target(uint32_t gpu_addr)
{
	if (!current())
		return;
	target = gpu_addr;
}

/* The target goes in with the frame: a scene still rendering stores to
 * the one it was given. */
static void put_target(void)
{
	sgx_set_constant(sgx_ptr(mem, SGX_SCENE_TILE_STORE0), 0, target);
	sgx_set_constant(sgx_ptr(mem, SGX_SCENE_TILE_STORE1), 0, target);
	*word(SGX_SCENE_BG_TEXTURE) = target & ~3u;
}

uint32_t sgx_draw_get_target(void)
{
	return target;
}

const char *sgx_draw_get_failure(void)
{
	return failure;
}

bool sgx_draw_is_refused(void)
{
	return refused;
}

/* The end of each ring the kick's status entries report. */
static uint32_t ring_end(unsigned list, unsigned i, bool last)
{
	if (list == 0 && i == SGX_SCENE_TA_VDM)
		return vdm_at + END_BYTES - SGX_SCENE_VDM;
	if (list == 0 && i == SGX_SCENE_TA_PV)
		return pv_end - SGX_SCENE_PV;
	if (list == 0 && i == SGX_SCENE_TA_MT)
		return mt_at - SGX_SCENE_MT;
	if (list == 1 && i == SGX_SCENE_3D_PP)
		return pp_end - SGX_SCENE_PP;
	return list ? sgx_scene_3d_status[last][i].value : sgx_scene_ta_status[last][i].value;
}

static bool kick(bool last)
{
	volatile uint32_t *c = word(SGX_SCENE_CCB + ccb_at);
	for (unsigned i = 0; i < CMD_BYTES / 4; i++)
		c[i] = 0;
	for (unsigned i = 0; i < SGX_SCENE_CMD_WORDS; i++)
		c[sgx_scene_cmd[i].off / 4] = sgx_scene_cmd[i].value;
	c[CMD_FLAGS_A / 4] = last        ? SGX_SCENE_A_LAST :
			     scenes == 1 ? SGX_SCENE_A_FIRST_EVER :
					   SGX_SCENE_A_FIRST;
	if (last) {
		c[CMD_FLAGS_B / 4] = SGX_SCENE_B_LAST;
		c[CMD_END / 4] = SGX_SCENE_END_LAST;
	}
	c[CMD_STREAM / 4] = last ? vdm_at : SGX_SCENE_STREAM_FIRST;
	c[CMD_RTDATA / 4] = rtdata[rt_index];
	c[CMD_REGIONS / 4] = regions[rt_index];
	*word(SGX_SCENE_RT_PENDING) += 1;
	kicks++;

	volatile uint32_t *sh = c + CMD_SHARED / 4;
	if (last) {
		volatile uint32_t *s = word(SGX_SCENE_TA3D_SYNC);
		sh[SH_TA3D_DONE / 4] = SGX_SCENE_TA3D_SYNC + 4 * WRITE_DONE;
		sh[SH_TA3D_PENDING / 4] = s[WRITE_PENDING]++;
	}
	sh[SH_TA_COUNT / 4] = SGX_SCENE_TA_STATUS;
	sh[SH_3D_COUNT / 4] = SGX_SCENE_3D_STATUS;
	for (unsigned i = 0; i < SGX_SCENE_TA_STATUS; i++) {
		sh[SH_TA_STATUS / 4 + 2 * i] = sgx_scene_ta_status[last][i].addr;
		sh[SH_TA_STATUS / 4 + 2 * i + 1] = i == SGX_SCENE_TA_SEQ ? kicks :
									   ring_end(0, i, last);
	}
	for (unsigned i = 0; i < SGX_SCENE_3D_STATUS; i++) {
		sh[SH_3D_STATUS / 4 + 2 * i] = sgx_scene_3d_status[last][i].addr;
		sh[SH_3D_STATUS / 4 + 2 * i + 1] = i == SGX_SCENE_3D_SEQ ? scenes :
									   ring_end(1, i, last);
	}
	sh[SH_SRC_COUNT / 4] = 0;
	if (!last) {
		volatile uint32_t *l = word(SGX_SCENE_SYNC_LIST), *s = word(SGX_SCENE_SURFACE_SYNC);
		l[1] = 1;
		l[2] = s[READ_PENDING];
		l[3] = SGX_SCENE_SURFACE_SYNC + 4 * READ_DONE;
		l[4] = s[WRITE_PENDING]++;
		l[5] = SGX_SCENE_SURFACE_SYNC + 4 * WRITE_DONE;
		l[6] = s[READ2_PENDING];
		l[7] = SGX_SCENE_SURFACE_SYNC + 4 * READ2_DONE;
	}
	dmb();
	sh[SH_FLAGS / 4] |= SH_READY;
	dmb();
	ccb_at = (ccb_at + CMD_SIZE) % CCB_SIZE;
	*word(SGX_SCENE_CCB_CTL) = ccb_at;
	uint32_t cc = cache | (inval && !last ? SGX_CACHE_INVAL_DATA : 0);
	cache = 0;
	return sgx_submit_ta(SGX_SCENE_HW_CONTEXT, cc);
}

static bool synced(uint32_t addr)
{
	volatile uint32_t *s = word(addr);
	return s[WRITE_DONE] == s[WRITE_PENDING];
}

static bool done(bool last)
{
	volatile uint32_t *ctl = word(SGX_SCENE_CCB_CTL);
	if (ctl[1] != ctl[0] ||
	    (int32_t)(*word(sgx_scene_ta_status[0][SGX_SCENE_TA_SEQ].addr) - kicks) < 0)
		return false;
	return !last ||
	       ((int32_t)(*word(sgx_scene_3d_status[0][SGX_SCENE_3D_SEQ].addr) - scenes) >= 0 &&
		!*word(SGX_SCENE_DETAILS_ACCESS) && !*word(SGX_SCENE_SYNC_LIST_ACCESS) &&
		synced(SGX_SCENE_TA3D_SYNC) && synced(SGX_SCENE_SURFACE_SYNC));
}

static bool wait(bool last, uint32_t *us)
{
	uint32_t t0 = time_us();
	while (!done(last)) {
		if (time_us() - t0 > WAIT_US) {
			volatile uint32_t *ctl = word(SGX_SCENE_CCB_CTL),
					  *a = word(SGX_SCENE_TA3D_SYNC),
					  *b = word(SGX_SCENE_SURFACE_SYNC);
			snprintf(
				failure, sizeof failure,
				"%s kick %lu not done: queue %lu read %lu, kicks done %lu, scenes done %lu of %lu, "
				"held %lu %lu, syncs %lu/%lu %lu/%lu",
				last ? "last" : "first", kicks, ctl[0], ctl[1],
				*word(sgx_scene_ta_status[0][SGX_SCENE_TA_SEQ].addr),
				*word(sgx_scene_3d_status[0][SGX_SCENE_3D_SEQ].addr), scenes,
				*word(SGX_SCENE_DETAILS_ACCESS), *word(SGX_SCENE_SYNC_LIST_ACCESS),
				a[WRITE_DONE], a[WRITE_PENDING], b[WRITE_DONE], b[WRITE_PENDING]);
			stuck = true;
			return false;
		}
		wdt_feed();
		sgx_wait_irq();
	}
	*us = time_us() - t0;
	return true;
}

static uint32_t offset(uint32_t addr, uint32_t base)
{
	return (addr - base) >> 4;
}

static void vdm(uint32_t a, uint32_t b)
{
	*word(vdm_at) = a;
	*word(vdm_at + 4) = b;
	vdm_at += 8;
}

/* A state block and the MTE-copy entry that loads it, launched with the
 * toggle the driver flips at every launch. */
static void state(const uint32_t *block, unsigned n)
{
	unsigned k = n == 4 ? 0 : n == 9 ? 1 : n == 18 ? 2 : 3;
	put(pv_at, block, n);
	uint32_t entry[32] = { pv_at, sgx_scene_mte_copy[k][1], 0, 0, sgx_scene_mte_copy[k][2] };
	memcpy(&entry[12], sgx_scene_mte_code, sizeof sgx_scene_mte_code);
	put(mt_at, entry, 32);
	vdm(SGX_SCENE_LAUNCH | offset(mt_at, SGX_SCENE_VERTEX_BASE),
	    SGX_SCENE_MTE_WORD | (launches & 1) | (n + 3) >> 2);
	launches++;
	mt_at += 0x80;
	pv_end = pv_at + 4 * n;
	pv_at += (4 * n + 31) & ~31u;
}

static void vertex_program(const uint32_t *data, uint32_t v)
{
	uint32_t p[24] = { 0 };
	memcpy(p, data, 12 * 4);
	memcpy(&p[12], sgx_scene_vprog_code, sizeof sgx_scene_vprog_code);
	p[0] = v;
	p[2] = v + 8;
	put(pv_at, p, 24);
	pv_end = pv_at + 18 * 4;
	pv_at += 0x60;
}

static void colour_vertex_program(uint32_t v)
{
	uint32_t p[24] = { 0 };
	memcpy(p, sgx_scene_vprog_colour, sizeof sgx_scene_vprog_colour);
	memcpy(&p[12], sgx_scene_vprog_colour_code, sizeof sgx_scene_vprog_colour_code);
	p[0] = v;
	p[2] = v + 8;
	p[4] = v + 16;
	put(pv_at, p, 24);
	pv_end = pv_at + 20 * 4;
	pv_at += 0x60;
}

/* A constants block and its upload, 0x80 bytes: the descriptor (the
 * program's address) is the second half. */
static uint32_t secondary(uint32_t at, const uint32_t *consts, const uint32_t *desc)
{
	uint32_t p[32] = { 0 };
	memcpy(p, consts, 16 * 4);
	p[16] = at;
	p[17] = desc[0];
	p[18] = desc[1];
	memcpy(&p[28], sgx_scene_sec_code, sizeof sgx_scene_sec_code);
	put(at, p, 32);
	return at + 0x40;
}

static void vertex_secondary(void)
{
	uint32_t c[16] = { pv_at - 4 };
	memcpy(&c[1], &sgx_scene_vsec_const[1], 9 * 4);
	uint32_t desc = secondary(pv_at, c, sgx_scene_vsec_desc);
	pv_end = desc + 0x3c;
	pv_at += 0x80;
	vdm(SGX_SCENE_LAUNCH | offset(desc, SGX_SCENE_VERTEX_BASE), SGX_SCENE_VSEC_WORD);
}

static void index_list(unsigned count, uint32_t program, bool colour)
{
	uint32_t w[6];
	memcpy(w, sgx_scene_index_list, sizeof w);
	if (colour) {
		w[4] = sgx_scene_colour_index[0];
		w[5] = sgx_scene_colour_index[1];
	}
	w[0] |= count;
	w[1] = SGX_SCENE_INDICES;
	w[4] |= offset(program, SGX_SCENE_VERTEX_BASE);
	put(vdm_at, w, 6);
	vdm_at += 24;
}

static uint32_t program_word(uint32_t addr)
{
	return SGX_SCENE_PROGRAM_WORD | offset(addr, SGX_SCENE_PIXEL_BASE);
}

static bool power_of_two(uint32_t v)
{
	return !(v & (v - 1));
}

static bool valid(const struct sgx_frame *f)
{
	if (!f->n_draws || f->n_draws > SGX_DRAW_MAX_DRAWS || f->draws[0].kind != SGX_DRAW_FLAT)
		return false;
	unsigned flats = 0;
	/* A row texture's width goes into bits 3-8 of a sampling word whose
	 * next bits are filter bits: 960 wide drew streaks. */
	for (unsigned i = 0; i < f->n_draws; i++) {
		const struct sgx_draw *d = &f->draws[i];
		if (!d->count || d->count % 3 || d->count > SGX_DRAW_MAX_VERTS)
			return false;
		if (d->kind == SGX_DRAW_FLAT) {
			flats++;
			if (i && (d->blend || f->draws[i - 1].kind == SGX_DRAW_FLAT))
				return false;
		} else if ((d->kind != SGX_DRAW_TEXTURED && d->kind != SGX_DRAW_COLOURED) ||
			   !d->blend || d->tex & (SGX_PAGE - 1) || d->width % 32 ||
			   (d->linear && !d->tiled) || (!d->tiled && d->width > 512) ||
			   d->width > 2048 || !d->height || d->height > 2048 ||
			   power_of_two(d->width) || power_of_two(d->height)) {
			return false;
		}
	}
	return !f->draws[0].blend || flats == 1;
}

static bool same_texture(const struct sgx_draw *a, const struct sgx_draw *b)
{
	return a->kind == b->kind && a->tex == b->tex && a->width == b->width &&
	       a->height == b->height && a->linear == b->linear && a->tiled == b->tiled;
}

/* A texture's pixel program, written at its first use in the frame by
 * draws of one kind and shared by the draws of that kind after. A
 * coloured draw's takes 0x60 of the ring, as the driver's does. */
static uint32_t texture_program(const struct sgx_draw *d, const struct sgx_draw *draws, unsigned i,
				uint32_t *slots)
{
	for (unsigned j = 0; j < i; j++)
		if (same_texture(&draws[j], d))
			return slots[j];
	bool colour = d->kind == SGX_DRAW_COLOURED;
	uint32_t p[16], size = (uint32_t)(d->width - 1) << 12 | (uint32_t)(d->height - 1);
	memcpy(p, colour ? sgx_scene_colour_program : sgx_scene_tex_program, sizeof p);
	if (d->tiled) {
		p[TEX_PROGRAM_SAMPLING] = sgx_scene_sampling[d->linear];
		p[TEX_PROGRAM_SIZE] = SGX_SCENE_TEX_FORMAT | size;
	} else {
		p[TEX_PROGRAM_SAMPLING] = ROWS_STRIDE | ((uint32_t)(d->width - 1) & ~7u);
		p[TEX_PROGRAM_SIZE] = ROWS_SIZE | (uint32_t)rows_format << 24 | size;
	}
	p[TEX_PROGRAM_ADDR] = d->tex;
	put(pc_at, p, 16);
	uint32_t at = pc_at;
	pc_at += colour ? 0x60 : 0x40;
	return at;
}

/* Its code, written where the driver writes it at its first use, after
 * the textured program's. */
static void put_colour_code(void)
{
	if (colour_code)
		return;
	put(SGX_SCENE_COLOUR_FS_CODE, sgx_scene_colour_fs, 4);
	put(SGX_SCENE_COLOUR_VS_CODE, sgx_scene_colour_vs, 12);
	colour_code = true;
}

static void coloured(const struct sgx_draw *d, const struct sgx_draw *prev, uint32_t q)
{
	uint32_t program = pv_at;
	colour_vertex_program(d->verts);
	/* Without a secondary program its pixel ring's end is rounded up. */
	pp_end = (pp_end + 31) & ~31u;
	if (prev->kind == SGX_DRAW_COLOURED && same_texture(prev, d)) {
		index_list(d->count, program, true);
		return;
	}
	if (prev->kind == SGX_DRAW_FLAT) {
		uint32_t b[9];
		memcpy(b, sgx_scene_colour_block9, sizeof b);
		b[5] = program_word(q);
		state(b, 9);
	} else {
		uint32_t b[7];
		unsigned n = prev->kind != SGX_DRAW_COLOURED ? 7 : 4;
		memcpy(b, n == 7 ? sgx_scene_colour_block7 : sgx_scene_colour_block4, 4 * n);
		b[3] = program_word(q);
		state(b, n);
	}
	vertex_secondary();
	index_list(d->count, program, true);
}

static void put_draws(const struct sgx_frame *f)
{
	static uint32_t slots[SGX_DRAW_MAX_DRAWS];
	vdm_at = SGX_SCENE_VDM + SGX_SCENE_VDM_PREFIX;
	pv_at = SGX_SCENE_PV + SGX_SCENE_PV_PREFIX;
	mt_at = SGX_SCENE_MT + SGX_SCENE_MT_PREFIX;
	pp_at = SGX_SCENE_PP + SGX_SCENE_PP_PREFIX;
	pc_at = SGX_SCENE_PC + SGX_SCENE_PC_PREFIX;
	pp_end = pp_at;
	/* The clear's two launches: of their toggles only the first one's
	 * shows, the second's word count being odd. */
	*word(SGX_SCENE_MTE_LAUNCH) = SGX_SCENE_MTE_WORD | (launches & 1) | 2;
	launches += SGX_SCENE_BG_LAUNCHES;
	for (unsigned i = 0; i < f->n_draws; i++) {
		const struct sgx_draw *d = &f->draws[i], *prev = i ? &f->draws[i - 1] : NULL;
		uint32_t program;
		if (d->kind == SGX_DRAW_FLAT) {
			if (!i) {
				*word(SGX_SCENE_FLAT_PROGRAM) = d->verts;
				*word(SGX_SCENE_FLAT_PROGRAM + 8) = d->verts + 8;
				uint32_t b[18];
				memcpy(b, sgx_scene_first_flat, sizeof b);
				b[1] = sgx_scene_isp[d->blend];
				state(b, 18);
				program = SGX_SCENE_FLAT_PROGRAM;
			} else {
				program = pv_at;
				vertex_program(sgx_scene_vprog_flat, d->verts);
				state(sgx_scene_flat_block, 9);
			}
			vertex_secondary();
		} else if (d->kind == SGX_DRAW_COLOURED) {
			put_colour_code();
			coloured(d, prev, slots[i] = texture_program(d, f->draws, i, slots));
			continue;
		} else {
			uint32_t q = slots[i] = texture_program(d, f->draws, i, slots);
			uint32_t c[16] = { 0 };
			c[ALPHA_WORD] = d->alpha;
			uint32_t s = secondary(pp_at, c, sgx_scene_psec_desc);
			pp_end = s + 0x3c;
			pp_at += 0x80;
			program = pv_at;
			vertex_program(sgx_scene_vprog_tex, d->verts);
			if (prev->kind == SGX_DRAW_FLAT) {
				uint32_t b[9];
				memcpy(b, sgx_scene_tex_block9, sizeof b);
				b[3] = program_word(s);
				b[5] = program_word(q);
				state(b, 9);
			} else if (prev->kind == SGX_DRAW_COLOURED) {
				uint32_t b[7];
				memcpy(b, sgx_scene_tex_block7, sizeof b);
				b[1] = program_word(s);
				b[3] = program_word(q);
				state(b, 7);
			} else {
				uint32_t b[4];
				memcpy(b, sgx_scene_tex_block4, sizeof b);
				b[1] = program_word(s);
				b[3] = program_word(q);
				state(b, 4);
			}
			if (!same_texture(prev, d))
				vertex_secondary();
		}
		index_list(d->count, program, false);
	}
	put(vdm_at, sgx_scene_end, 7);
}

static void put_frame(const struct sgx_frame *f)
{
	put_target();
	for (unsigned i = 0; i < SGX_SCENE_CLEARS; i++)
		*word(SGX_SCENE_CLEAR + i * SGX_SCENE_CLEAR_STEP) = f->clear;
	const uint32_t *b = sgx_scene_blend[f->draws[0].blend];
	for (unsigned i = 0; i < 3; i++)
		word(SGX_SCENE_BLEND_CODE)[i] = b[i];
	put_draws(f);

	volatile uint32_t *d = word(SGX_SCENE_DETAILS);
	for (unsigned i = 0; i < 34; i++)
		d[DETAILS_REGS / 4 + i] = sgx_scene_regs3d[i];
	d[DETAILS_REGIONS / 4] = regions[rt_index];
	d[DETAILS_DATASET / 4] = SGX_SCENE_DATASET;
	d[DETAILS_RTDATA / 4] = rtdata[rt_index];
	d[DETAILS_SCENE / 4] = 0;
	*word(SGX_SCENE_DETAILS_ACCESS) = 1;
	*word(SGX_SCENE_SYNC_LIST_ACCESS) = 1;
}

/* The render of the scene in flight, waited for. */
static bool settle(void)
{
	if (!busy)
		return true;
	busy = false;
	last_scene = rendering;
	uint32_t us;
	last_ok = current() && !stuck && wait(true, &us);
	if (!last_ok) {
		if (!stuck)
			snprintf(failure, sizeof failure, "the GPU stopped while a scene rendered");
		stuck = true;
	}
	return last_ok;
}

static uint32_t kick_frame(const struct sgx_frame *f, struct sgx_times *t)
{
	refused = false;
	if (!settle())
		return 0;
	refused = true;
	if (!current() || stuck || !sgx_is_running()) {
		snprintf(failure, sizeof failure, "no scene, or the GPU is off");
		return 0;
	}
	if (!valid(f)) {
		snprintf(failure, sizeof failure, "draws of a kind not recorded");
		return 0;
	}
	if (*word(SGX_SCENE_DETAILS_ACCESS) || *word(SGX_SCENE_SYNC_LIST_ACCESS)) {
		snprintf(failure, sizeof failure, "the last scene still holds its render details");
		return 0;
	}
	refused = false;
	scenes++;
	rt_index ^= 1;
	put_frame(f);
	bool ok = kick(false) && wait(false, &t->ta_us);
	if (ok) {
		vdm_at += END_BYTES;
		put(vdm_at, sgx_scene_end, 7);
		render_t0 = time_us();
		ok = kick(true);
	}
	if (!ok) {
		stuck = true;
		return 0;
	}
	busy = true;
	rendering = scenes;
	return scenes;
}

uint32_t sgx_draw_kick(const struct sgx_frame *f, struct sgx_times *t)
{
	uint32_t ticket = kick_frame(f, t);
	verts_used = 0;
	return ticket;
}

bool sgx_draw_finish(uint32_t ticket, struct sgx_times *t)
{
	if (busy && ticket == rendering) {
		settle();
		t->render_us = time_us() - render_t0;
	}
	return ticket == last_scene ? last_ok : ticket && (int32_t)(last_scene - ticket) > 0;
}

bool sgx_draw_is_busy(void)
{
	return busy;
}

bool sgx_draw_frame(const struct sgx_frame *f, struct sgx_times *t)
{
	uint32_t ticket = sgx_draw_kick(f, t);
	return ticket && sgx_draw_finish(ticket, t);
}
