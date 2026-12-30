/* Drawing on the Adreno 504 straight into a linear buffer, without GMEM. */
#include <string.h>
#include "asteroid.h"
#include "gpu/a5xx_draw.h"
#include "gpu/a5xx_ring.h"
#include "gpu/a5xx_shaders.h"

#define RB_CCU_CNTL                  0x0cc7
#define PC_MODE_CNTL                 0x0d02
#define HLSQ_TIMEOUT_THRESHOLD_0     0x0e00
#define HLSQ_MODE_CNTL               0x0e06
#define VFD_MODE_CNTL                0x0e42
#define VPC_MODE_CNTL                0x0e62
#define UCHE_CACHE_INVALIDATE_MIN_LO 0x0e91
#define SP_DBG_ECO_CNTL              0x0ec0
#define SP_MODE_CNTL                 0x0ec2
#define GRAS_CL_CNTL                 0xe000
#define GRAS_VS_CL_CNTL              0xe001
#define GRAS_UNKNOWN_E004            0xe004
#define GRAS_CNTL                    0xe005
#define GRAS_CL_VPORT_XOFFSET_0      0xe010
#define GRAS_SU_CNTL                 0xe090
#define GRAS_SU_POINT_MINMAX         0xe091
#define GRAS_SU_LAYERED              0xe093
#define GRAS_SU_DEPTH_PLANE_CNTL     0xe094
#define GRAS_SU_POLY_OFFSET_SCALE    0xe095
#define GRAS_SU_DEPTH_BUFFER_INFO    0xe098
#define GRAS_SU_CONSERVATIVE_RAS     0xe099
#define GRAS_SC_CNTL                 0xe0a0
#define GRAS_SC_BIN_CNTL             0xe0a1
#define GRAS_SC_RAS_MSAA_CNTL        0xe0a2
#define GRAS_SC_SCREEN_SCISSOR_CNTL  0xe0a4
#define GRAS_SC_SCREEN_SCISSOR_TL_0  0xe0aa
#define GRAS_SC_VIEWPORT_SCISSOR_0   0xe0ca
#define GRAS_SC_WINDOW_SCISSOR_TL    0xe0ea
#define GRAS_LRZ_CNTL                0xe100
#define RB_CNTL                      0xe140
#define RB_RENDER_CNTL               0xe141
#define RB_RAS_MSAA_CNTL             0xe142
#define RB_RENDER_CONTROL0           0xe144
#define RB_FS_OUTPUT_CNTL            0xe146
#define RB_RENDER_COMPONENTS         0xe147
#define RB_MRT_CONTROL(n)            (0xe150 + (n) * 7)
#define RB_MRT_BUF_INFO(n)           (0xe152 + (n) * 7)
#define RB_BLEND_RED                 0xe1a0
#define RB_ALPHA_CONTROL             0xe1a8
#define RB_BLEND_CNTL                0xe1a9
#define RB_DEPTH_PLANE_CNTL          0xe1b0
#define RB_DEPTH_CNTL                0xe1b1
#define RB_DEPTH_BUFFER_INFO         0xe1b2
#define RB_STENCIL_CONTROL           0xe1c0
#define RB_STENCIL_INFO              0xe1c1
#define RB_STENCILREFMASK            0xe1c6
#define RB_WINDOW_OFFSET             0xe1d0
#define RB_RESOLVE_CNTL_1            0xe211
#define RB_CLEAR_CNTL                0xe21c
#define RB_DEPTH_FLAG_BUFFER_BASE_LO 0xe240
#define RB_MRT_FLAG_BUFFER(n)        (0xe243 + (n) * 4)
#define VPC_CNTL_0                   0xe280
#define VPC_VARYING_INTERP           0xe282
#define VPC_VARYING_PS_REPL          0xe28a
#define VPC_UNKNOWN_E292             0xe292
#define VPC_VAR_DISABLE              0xe294
#define VPC_GS_SIV_CNTL              0xe298
#define VPC_CLIP_CNTL                0xe29a
#define VPC_PACK                     0xe29d
#define VPC_FS_PRIMITIVEID_CNTL      0xe2a0
#define VPC_SO_BUF_CNTL              0xe2a1
#define VPC_SO_OVERRIDE              0xe2a2
#define VPC_SO(n)                    (0xe2a7 + (n) * 7)
#define PC_PRIMITIVE_CNTL            0xe384
#define PC_PRIM_VTX_CNTL             0xe385
#define PC_RASTER_CNTL               0xe388
#define PC_CLIP_CNTL                 0xe389
#define PC_RESTART_INDEX             0xe38c
#define PC_GS_LAYERED                0xe38d
#define PC_GS_PARAM                  0xe38e
#define PC_HS_PARAM                  0xe38f
#define PC_POWER_CNTL                0xe3b0
#define VFD_CONTROL_0                0xe400
#define VFD_CONTROL_1                0xe401
#define VFD_INDEX_OFFSET             0xe408
#define VFD_FETCH(n)                 (0xe40a + (n) * 4)
#define VFD_DECODE(n)                (0xe48a + (n) * 2)
#define VFD_DEST_CNTL(n)             (0xe4ca + (n))
#define VFD_POWER_CNTL               0xe4f0
#define SP_SP_CNTL                   0xe580
#define SP_VS_CONFIG                 0xe584
#define SP_CS_CONFIG                 0xe589
#define SP_VS_CONFIG_MAX_CONST       0xe58a
#define SP_FS_CONFIG_MAX_CONST       0xe58b
#define SP_VS_CTRL_REG0              0xe590
#define SP_PRIMITIVE_CNTL            0xe592
#define SP_VS_OUT(n)                 (0xe593 + (n))
#define SP_VS_VPC_DST(n)             (0xe5a3 + (n))
#define SP_UNKNOWN_E5AB              0xe5ab
#define SP_VS_OBJ_START_LO           0xe5ac
#define SP_FS_CTRL_REG0              0xe5c0
#define SP_UNKNOWN_E5C2              0xe5c2
#define SP_FS_OBJ_START_LO           0xe5c3
#define SP_BLEND_CNTL                0xe5c9
#define SP_FS_OUTPUT_CNTL            0xe5ca
#define SP_FS_OUTPUT                 0xe5cb
#define SP_FS_MRT(n)                 (0xe5d3 + (n))
#define SP_UNKNOWN_E5DB              0xe5db
#define SP_HS_CTRL_REG0              0xe600
#define SP_GS_CTRL_REG0              0xe640
#define TPL1_VS_TEX_COUNT            0xe700
#define TPL1_TP_RAS_MSAA_CNTL        0xe704
#define TPL1_FS_TEX_COUNT            0xe750
#define TPL1_TP_FS_ROTATION_CNTL     0xe764
#define HLSQ_CONTROL_0               0xe784
#define HLSQ_UPDATE_CNTL             0xe78a
#define HLSQ_VS_CONFIG               0xe78b
#define HLSQ_CS_CONFIG               0xe790
#define HLSQ_VS_CNTL                 0xe791
#define HLSQ_UNKNOWN(n)              (0xe7c0 + (n) * 5)
#define HLSQ_CONSTLEN(n)             (0xe7c3 + (n) * 5)

/* The order of HLSQ_CONSTLEN, which is not that of the CONFIGs. */
#define HLSQ_STAGE_VS 0
#define HLSQ_STAGE_FS 4
#define HLSQ_STAGES   6

#define CP_WAIT_FOR_IDLE           0x26
#define CP_LOAD_STATE4             0x30
#define CP_DRAW_INDX_OFFSET        0x38
#define CP_SET_DRAW_STATE          0x43
#define CP_EVENT_WRITE             0x46
#define CP_SET_VISIBILITY_OVERRIDE 0x64
#define CP_SET_RENDER_MODE         0x6c

#define EVENT_CACHE_FLUSH_TS       (4 | 1u << 31) /* with an interrupt */
#define EVENT_CCU_INVALIDATE_COLOR 25
#define EVENT_CCU_FLUSH_COLOR_TS   29
#define EVENT_LRZ_FLUSH            38
#define RENDER_MODE_BYPASS         1
#define RB_CNTL_BYPASS             BIT(17)

#define LOAD_STATE(block, source, units) ((source) << 16 | (block) << 18 | (units) << 22)
#define BLOCK_FS_TEXTURE                 4
#define BLOCK_VS_SHADER                  8
#define BLOCK_FS_SHADER                  12
#define SOURCE_DIRECT                    0
#define SOURCE_INDIRECT                  2
#define TYPE_SHADER                      0 /* or sampler */
#define TYPE_CONSTANTS                   1

/* Triangles, indices counted, 32 bits wide, no visibility stream. */
#define DRAW_TRIANGLES 0x884

#define FORMAT_RGBA8           0x30
#define FORMAT_A8              0x03
#define SWAP_WXYZ              1
#define MRT_SWAP(swap)         ((swap) << 13)
#define MSAA_OFF               BIT(2)
#define XY(x, y)               ((x) | (y) << 16)
#define UCHE_INVALIDATE_ALL    0x12
#define HLSQ_UPDATE_ALL        0x000fffff
#define HLSQ_UPDATE_PROGRAM    0x020fffff
#define TRIANGLES_BOTH_FACES   0x12
#define SU_CNTL_HALF_LINE      0x14
#define PC_PROVOKING_LAST      BIT(10)
#define VPC_CNTL_VARYING       BIT(11)
#define VPC_CNTL_ALWAYS        BIT(16)
#define VPC_PACK_NO_POINT_SIZE (0xffu << 8)
#define CLIP_NO_DISTANCES      0x00ffff00
#define IJ_PERSP_PIXEL         BIT(0)
#define NO_REGISTERS           (GPU_REG_NONE * 0x01010101u)
#define HLSQ_CONTROL_0_DRAW    0x881 /* four quads a thread */
#define HLSQ_PRIM_ALLOC        0x3f
#define SHADER_END             64 /* of the instruction memory, in groups of 16 */
#define CONFIG_ENABLED         BIT(0)
#define VS_CTRL_ALWAYS         0x6
#define FS_CTRL_ALWAYS         (0x6 | BIT(3) | BIT(18)) /* four quads */
#define FS_CTRL_VARYING        BIT(16)
#define FS_CTRL_PIXLOD         BIT(20)
#define CTRL_FOOTPRINT(full)   ((full) << 10)
#define FS_OUTPUT_ONE_COLOR    (1 | GPU_REG_NONE << 5 | GPU_REG_NONE << 13)
#define MRT_COPY               0x7e0
#define MRT_BLEND              0x3
#define FACTORS_COPY           0x00010001
#define FACTORS_SOURCE_OVER    0x07010701
#define SP_BLEND_ALWAYS        BIT(8)
#define RB_BLEND_ALL_SAMPLES   0xffff0000u
#define VFD_DECODE_FLOAT(n)    (BIT(30) | BIT(31) | (n) << 20)
#define TEX_CLAMP_TO_EDGE      (1 << 5 | 1 << 8 | 1 << 11)
#define TEX_FILTER(filter)     ((filter) << 1 | (filter) << 3)
#define TEX_MAX_LOD_EIGHTH     (32 << 8)
#define TEX_SWIZZLE(r, g, b, a) \
	((uint32_t)(r) << 4 | (uint32_t)(g) << 7 | (uint32_t)(b) << 10 | (uint32_t)(a) << 13)
#define TEX_FORMAT(format)      ((uint32_t)(format) << 22)
#define TEX_SIZE(width, height) ((width) | (height) << 15)
#define TEX_PITCH_2D(bytes)     ((bytes) << 7 | 1u << 29)
#define TEX_DEPTH_1             (1 << 17)

#define TARGET_ALIGN  64
#define TEXTURE_ALIGN 64
#define SAMPLER_WORDS 4
#define TEXTURE_WORDS 12
#define CONST_GROUP   4 /* vec4s that are loaded at a time */

_Static_assert(SHADERS_AT + GPU_SHADERS * SHADER_SPACING <= A5XX_MEMORY_SIZE &&
		       A5XX_MEMORY_SIZE <= GPU_MEM_SIZE,
	       "GPU memory overlaps");

struct run {
	uint16_t reg, count;
};

static const struct gpu_shader *vertex_shader;
static uint32_t seqno;
static bool drawn;

static uint32_t bits_of(float value)
{
	uint32_t bits;
	memcpy(&bits, &value, sizeof bits);
	return bits;
}

static void emit_wait_idle(void)
{
	a5xx_emit(a5xx_packet7(CP_WAIT_FOR_IDLE, 0));
}

static void emit_values(uint32_t reg, uint32_t count, const uint32_t *values)
{
	a5xx_emit(a5xx_packet4(reg, count));
	for (uint32_t i = 0; i < count; i++)
		a5xx_emit(values[i]);
}

#define emit_regs(reg, ...)                                             \
	emit_values(reg, sizeof((const uint32_t[]){ __VA_ARGS__ }) / 4, \
		    (const uint32_t[]){ __VA_ARGS__ })

static void emit_zeros(uint32_t reg, uint32_t count)
{
	a5xx_emit(a5xx_packet4(reg, count));
	while (count--)
		a5xx_emit(0);
}

static void emit_settings(const struct a5xx_reg *settings, unsigned count)
{
	for (unsigned i = 0; i < count; i++)
		a5xx_emit_reg(settings[i].reg, settings[i].value);
}

static void emit_event(uint32_t event)
{
	a5xx_emit(a5xx_packet7(CP_EVENT_WRITE, 1));
	a5xx_emit(event);
}

static void emit_event_write(uint32_t event, uint32_t offset, uint32_t value)
{
	a5xx_emit(a5xx_packet7(CP_EVENT_WRITE, 4));
	a5xx_emit(event);
	a5xx_emit_address(offset);
	a5xx_emit(value);
}

static void sync_state(void)
{
	if (!drawn)
		return;
	a5xx_ring_reserve(1);
	emit_wait_idle();
	drawn = false;
}

void a5xx_draw_start(void)
{
	for (unsigned shader_id = 0; shader_id < GPU_SHADERS; shader_id++) {
		const struct gpu_shader *shader = &a5xx_shaders[shader_id];
		volatile uint32_t *code = a5xx_memory(SHADERS_AT + shader_id * SHADER_SPACING);
		for (uint32_t i = 0; i < SHADER_SPACING / 4; i++)
			code[i] = i < shader->ndwords ? shader->code[i] : 0;
	}
	*a5xx_memory(SCRATCH_FENCE) = seqno = 0;
	vertex_shader = NULL;
	drawn = false;
}

static void emit_restore(void)
{
	static const struct a5xx_reg modes[] = {
		{ HLSQ_UPDATE_CNTL, HLSQ_UPDATE_ALL },
		{ PC_RESTART_INDEX, 0xffffffff },
		{ PC_RASTER_CNTL, TRIANGLES_BOTH_FACES },
		{ RB_MODE_CNTL, 0x00000044 },
		{ RB_DBG_ECO_CNTL, BIT(20) | RB_DP2_CLOCK_GATE_OFF },
		{ VFD_MODE_CNTL, 0 },
		{ PC_MODE_CNTL, 0x0000001f },
		{ SP_MODE_CNTL, 0x0000001e },
		{ SP_DBG_ECO_CNTL, 0x40000800 },
		{ TPL1_MODE_CNTL, 0x00000544 },
		{ VPC_DBG_ECO_CNTL, VPC_FLAT_OPT_OFF | VPC_LMLOADKILL_OFF },
		{ HLSQ_MODE_CNTL, 0x00000001 },
		{ VPC_MODE_CNTL, 0 },
		{ VPC_FS_PRIMITIVEID_CNTL, 0x000000ff },
		{ RB_CLEAR_CNTL, 0 },
	};
	static const struct run unused[] = {
		{ GRAS_SU_CONSERVATIVE_RAS, 1 },
		{ GRAS_SC_SCREEN_SCISSOR_CNTL, 1 },
		{ SP_VS_CONFIG_MAX_CONST, 1 },
		{ SP_FS_CONFIG_MAX_CONST, 1 },
		{ VPC_UNKNOWN_E292, 2 },
		{ GRAS_SC_BIN_CNTL, 1 },
		{ PC_GS_PARAM, 1 },
		{ PC_HS_PARAM, 1 },
		{ TPL1_TP_FS_ROTATION_CNTL, 1 },
		{ GRAS_UNKNOWN_E004, 1 },
		{ GRAS_SU_LAYERED, 1 },
		{ VPC_SO_BUF_CNTL, 1 },
		{ PC_GS_LAYERED, 1 },
		{ SP_UNKNOWN_E5AB, 1 },
		{ SP_UNKNOWN_E5C2, 1 },
		{ SP_UNKNOWN_E5DB, 1 },
		{ SP_HS_CTRL_REG0, 1 },
		{ SP_GS_CTRL_REG0, 1 },
		{ TPL1_VS_TEX_COUNT, 4 },
		{ TPL1_FS_TEX_COUNT, 2 },
		{ VPC_SO(0), 7 },
		{ VPC_SO(1), 7 },
		{ VPC_SO(2), 7 },
		{ VPC_SO(3), 7 },
	};
	static const uint32_t render_mode[] = { RENDER_MODE_BYPASS, 0, 0, 0, 0 };
	a5xx_emit(a5xx_packet7(CP_SET_RENDER_MODE, ARRAY_SIZE(render_mode)));
	for (unsigned i = 0; i < ARRAY_SIZE(render_mode); i++)
		a5xx_emit(render_mode[i]);
	emit_regs(UCHE_CACHE_INVALIDATE_MIN_LO, 0, 0, 0, 0, UCHE_INVALIDATE_ALL);
	emit_wait_idle();
	emit_settings(modes, ARRAY_SIZE(modes));
	emit_regs(HLSQ_TIMEOUT_THRESHOLD_0, 0x80, 0);
	for (unsigned i = 0; i < ARRAY_SIZE(unused); i++)
		emit_zeros(unused[i].reg, unused[i].count);
	for (unsigned i = 0; i < HLSQ_STAGES; i++)
		emit_zeros(HLSQ_UNKNOWN(i), 3);
	a5xx_emit(a5xx_packet7(CP_SET_DRAW_STATE, 3));
	a5xx_emit(BIT(18)); /* no groups */
	a5xx_emit(0);
	a5xx_emit(0);
	a5xx_emit_reg(GRAS_LRZ_CNTL, 1);
	emit_event(EVENT_LRZ_FLUSH);
	a5xx_emit_reg(GRAS_LRZ_CNTL, 0);
	emit_event(EVENT_CCU_INVALIDATE_COLOR);
	emit_wait_idle();
}

static void emit_target(const struct gpu_target *target)
{
	static const struct a5xx_reg settings[] = {
		{ PC_POWER_CNTL, 0 }, /* one shader processor */
		{ VFD_POWER_CNTL, 0 },
		{ RB_CCU_CNTL, 0x10000000 },
		{ RB_CNTL, RB_CNTL_BYPASS },
		{ RB_WINDOW_OFFSET, 0 },
		{ VPC_SO_OVERRIDE, 0 },
		{ GRAS_SU_DEPTH_BUFFER_INFO, 0 },
		{ RB_STENCIL_INFO, 0 },
		{ RB_RENDER_COMPONENTS, 0xf },
		{ RB_ALPHA_CONTROL, 0 },
		{ RB_STENCIL_CONTROL, 0 },
		{ RB_DEPTH_CNTL, 0 },
		{ RB_DEPTH_PLANE_CNTL, 0 },
		{ GRAS_SU_DEPTH_PLANE_CNTL, 0 },
		{ SP_FS_MRT(0), FORMAT_RGBA8 },
	};
	uint32_t last = XY(target->width - 1, target->height - 1);
	emit_settings(settings, ARRAY_SIZE(settings));
	emit_regs(GRAS_SC_WINDOW_SCISSOR_TL, 0, last);
	emit_regs(RB_RESOLVE_CNTL_1, 0, last);
	a5xx_emit(a5xx_packet7(CP_SET_VISIBILITY_OVERRIDE, 1));
	a5xx_emit(1);
	emit_zeros(RB_DEPTH_BUFFER_INFO, 5);
	emit_zeros(RB_DEPTH_FLAG_BUFFER_BASE_LO, 3);
	emit_zeros(RB_STENCILREFMASK, 2);

	emit_regs(RB_MRT_BUF_INFO(0), FORMAT_RGBA8 | (target->rgba ? 0 : MRT_SWAP(SWAP_WXYZ)),
		  target->pitch_bytes / 64, target->pitch_bytes * target->height / 64,
		  target->base + phys_offset, 0);
	emit_zeros(RB_MRT_FLAG_BUFFER(0), 4);
	for (unsigned i = 1; i < 8; i++) {
		emit_zeros(RB_MRT_CONTROL(i), 7);
		emit_zeros(SP_FS_MRT(i), 1);
		emit_zeros(RB_MRT_FLAG_BUFFER(i), 4);
	}
	emit_regs(TPL1_TP_RAS_MSAA_CNTL, 0, MSAA_OFF);
	emit_regs(RB_RAS_MSAA_CNTL, 0, MSAA_OFF);
	emit_regs(GRAS_SC_RAS_MSAA_CNTL, 0, MSAA_OFF);
	emit_regs(GRAS_SC_SCREEN_SCISSOR_TL_0, 0, last);
	emit_regs(GRAS_SC_VIEWPORT_SCISSOR_0, 0, last);
	emit_wait_idle();
	uint32_t half_width = bits_of((float)target->width / 2),
		 half_height = bits_of((float)target->height / 2),
		 minus_half_height = bits_of(-(float)target->height / 2);
	emit_regs(GRAS_CL_VPORT_XOFFSET_0, half_width, half_width, half_height, minus_half_height,
		  bits_of(0.5f), bits_of(0.5f));
	emit_zeros(RB_BLEND_RED, 8);
}

void a5xx_draw_begin(const struct gpu_target *target)
{
	if (target->base % TARGET_ALIGN || target->pitch_bytes % TARGET_ALIGN)
		log_printf("gpu: target %08lx pitch %lu not in steps of %u bytes\n", target->base,
			   target->pitch_bytes, TARGET_ALIGN);
	a5xx_ring_reserve(512);
	drawn = false;
	emit_restore();
	emit_target(target);
	a5xx_draw_blend(false);
}

static uint32_t shader_offset(enum gpu_shader_id shader_id)
{
	return SHADERS_AT + shader_id * SHADER_SPACING;
}

static void emit_shader(uint32_t block, enum gpu_shader_id shader_id)
{
	a5xx_emit(a5xx_packet7(CP_LOAD_STATE4, 3));
	a5xx_emit(LOAD_STATE(block, SOURCE_INDIRECT, (uint32_t)a5xx_shaders[shader_id].instrlen));
	a5xx_emit(a5xx_address(shader_offset(shader_id)) | TYPE_SHADER);
	a5xx_emit(0);
}

static void emit_shader_start(uint32_t reg, enum gpu_shader_id shader_id)
{
	emit_regs(reg, a5xx_address(shader_offset(shader_id)), 0, 0, 0, 0, 0);
}

static void emit_stages(const struct gpu_shader *vertex, const struct gpu_shader *fragment)
{
	uint32_t vs_consts = vertex->constlen / CONST_GROUP,
		 fs_consts = fragment->constlen / CONST_GROUP;
	uint32_t fs_code = (uint32_t)(SHADER_END - fragment->instrlen) << 8;
	uint32_t rest = fs_code | (vs_consts + fs_consts) << 1;
	uint32_t configs[] = { CONFIG_ENABLED, CONFIG_ENABLED | vs_consts << 1 | fs_code, rest,
			       rest, rest };
	emit_values(HLSQ_VS_CONFIG, ARRAY_SIZE(configs), configs);
	a5xx_emit_reg(HLSQ_CS_CONFIG, 0);
	emit_regs(HLSQ_VS_CNTL, (uint32_t)vertex->instrlen << 1, (uint32_t)fragment->instrlen << 1,
		  0, 0, 0);
	emit_values(SP_VS_CONFIG, ARRAY_SIZE(configs), configs);
	a5xx_emit_reg(SP_CS_CONFIG, 0);
	for (unsigned stage = 0; stage < HLSQ_STAGES; stage++) {
		if (stage == HLSQ_STAGE_VS)
			emit_regs(HLSQ_CONSTLEN(stage), vs_consts, vertex->instrlen);
		else if (stage == HLSQ_STAGE_FS)
			emit_regs(HLSQ_CONSTLEN(stage), fs_consts, fragment->instrlen);
		else
			emit_zeros(HLSQ_CONSTLEN(stage), 2);
	}
}

static void emit_varyings(const struct gpu_shader *vertex, const struct gpu_shader *fragment)
{
	uint32_t regs[(GPU_MAX_VARYINGS + 2) / 2] = { 0 };
	uint32_t places[(GPU_MAX_VARYINGS + 4) / 4] = { 0 };
	unsigned count = 0;
	for (; count <= fragment->nvar; count++) {
		bool is_position = count == fragment->nvar;
		uint32_t regid = is_position ? vertex->pos_regid : vertex->var[count].regid;
		uint32_t mask = is_position ? 0xf : fragment->var[count].compmask;
		uint32_t place = is_position ? fragment->total_in : fragment->var[count].inloc;
		regs[count / 2] |= (regid | mask << 8) << (count % 2 * 16);
		places[count / 4] |= place << (count % 4 * 8);
	}
	emit_regs(VPC_VAR_DISABLE, ~(BIT(fragment->total_in) - 1), ~0u, ~0u, ~0u);
	emit_values(SP_VS_OUT(0), (count + 1) / 2, regs);
	emit_values(SP_VS_VPC_DST(0), (count + 3) / 4, places);
	a5xx_emit_reg(PC_PRIM_VTX_CNTL, 0);
	a5xx_emit_reg(SP_PRIMITIVE_CNTL, count);
}

bool a5xx_draw_program(enum gpu_shader_id vs_id, enum gpu_shader_id fs_id)
{
	const struct gpu_shader *vertex = &a5xx_shaders[vs_id], *fragment = &a5xx_shaders[fs_id];
	bool interpolates = fragment->ij_regid != GPU_REG_NONE;
	uint32_t stride = fragment->total_in + 4u, color = fragment->color_regid;
	sync_state();
	a5xx_ring_reserve(256);
	emit_stages(vertex, fragment);
	a5xx_emit_reg(SP_VS_CTRL_REG0, VS_CTRL_ALWAYS | CTRL_FOOTPRINT(vertex->max_reg + 1u));
	emit_varyings(vertex, fragment);
	emit_shader_start(SP_VS_OBJ_START_LO, vs_id);
	emit_shader(BLOCK_VS_SHADER, vs_id);
	a5xx_emit_reg(VPC_CNTL_0,
		      stride | VPC_CNTL_ALWAYS | (fragment->total_in ? VPC_CNTL_VARYING : 0));
	emit_shader_start(SP_FS_OBJ_START_LO, fs_id);
	emit_regs(HLSQ_CONTROL_0, HLSQ_CONTROL_0_DRAW, HLSQ_PRIM_ALLOC, NO_REGISTERS,
		  (NO_REGISTERS & ~0xffu) | fragment->ij_regid, NO_REGISTERS);
	a5xx_emit_reg(SP_FS_CTRL_REG0, FS_CTRL_ALWAYS | CTRL_FOOTPRINT(fragment->max_reg + 1u) |
					       (fragment->total_in ? FS_CTRL_VARYING : 0) |
					       (fragment->pixlod ? FS_CTRL_PIXLOD : 0));
	a5xx_emit_reg(HLSQ_UPDATE_CNTL, HLSQ_UPDATE_PROGRAM);
	a5xx_emit_reg(VPC_GS_SIV_CNTL, 0xffff);
	a5xx_emit_reg(SP_SP_CNTL, 0x10);
	a5xx_emit_reg(GRAS_CNTL, interpolates ? IJ_PERSP_PIXEL : 0);
	emit_regs(RB_RENDER_CONTROL0, interpolates ? IJ_PERSP_PIXEL : 0, 0);
	emit_regs(SP_FS_OUTPUT, color, color, color, color, color, color, color, color);
	a5xx_emit_reg(VPC_PACK, fragment->total_in | VPC_PACK_NO_POINT_SIZE);
	emit_zeros(VPC_VARYING_INTERP, 8);
	emit_zeros(VPC_VARYING_PS_REPL, 8);
	a5xx_emit_reg(GRAS_VS_CL_CNTL, 0);
	a5xx_emit_reg(VPC_CLIP_CNTL, CLIP_NO_DISTANCES);
	a5xx_emit_reg(PC_CLIP_CNTL, 0);
	emit_shader(BLOCK_FS_SHADER, fs_id);
	emit_regs(VFD_CONTROL_1, NO_REGISTERS >> 8, NO_REGISTERS >> 16, NO_REGISTERS >> 16,
		  GPU_REG_NONE, 0);
	a5xx_emit_reg(GRAS_SU_CNTL, SU_CNTL_HALF_LINE);
	emit_regs(GRAS_SU_POINT_MINMAX, 0x00100010, 0x00000010);
	emit_zeros(GRAS_SU_POLY_OFFSET_SCALE, 3);
	a5xx_emit_reg(GRAS_CL_CNTL, 0);
	a5xx_emit_reg(PC_PRIMITIVE_CNTL, stride | PC_PROVOKING_LAST);
	a5xx_emit_reg(RB_FS_OUTPUT_CNTL, 1);
	a5xx_emit_reg(SP_FS_OUTPUT_CNTL, FS_OUTPUT_ONE_COLOR);
	vertex_shader = vertex;
	return true;
}

void a5xx_draw_consts(int stage, const float *values, unsigned nvec4)
{
	unsigned loaded = (nvec4 + CONST_GROUP - 1) / CONST_GROUP * CONST_GROUP;
	sync_state();
	a5xx_ring_reserve(4 + loaded * 4);
	a5xx_emit(a5xx_packet7(CP_LOAD_STATE4, 3 + loaded * 4));
	a5xx_emit(LOAD_STATE(stage == GPU_STAGE_VS ? BLOCK_VS_SHADER : BLOCK_FS_SHADER,
			     SOURCE_DIRECT, loaded));
	a5xx_emit(TYPE_CONSTANTS);
	a5xx_emit(0);
	for (unsigned i = 0; i < loaded * 4; i++)
		a5xx_emit(i < nvec4 * 4 ? bits_of(values[i]) : 0);
}

void a5xx_draw_texture(uint32_t addr, uint32_t width, uint32_t height, uint32_t pitch_bytes,
		       enum gpu_tex format)
{
	bool linear = format & GPU_TEX_LINEAR;
	uint32_t layout = TEX_FORMAT(FORMAT_RGBA8) | TEX_SWIZZLE(0, 1, 2, 3);
	format &= ~GPU_TEX_LINEAR;
	if (format == GPU_TEX_ALPHA)
		layout = TEX_FORMAT(FORMAT_A8) | TEX_SWIZZLE(0, 0, 0, 0);
	else if (format == GPU_TEX_RGBA_ALPHA)
		layout = TEX_FORMAT(FORMAT_RGBA8) | TEX_SWIZZLE(3, 3, 3, 3);
	if (addr % TEXTURE_ALIGN || pitch_bytes % TEXTURE_ALIGN)
		log_printf("gpu: texture %08lx pitch %lu not in steps of %u bytes\n", addr,
			   pitch_bytes, TEXTURE_ALIGN);
	const uint32_t sampler[SAMPLER_WORDS] = { TEX_CLAMP_TO_EDGE | TEX_FILTER(linear),
						  TEX_MAX_LOD_EIGHTH };
	const uint32_t texture[TEXTURE_WORDS] = {
		layout,
		TEX_SIZE(width, height),
		TEX_PITCH_2D(pitch_bytes),
		(pitch_bytes * height + 4095) >> 12,
		addr + phys_offset,
		TEX_DEPTH_1,
	};
	sync_state();
	a5xx_ring_reserve(2 * 4 + SAMPLER_WORDS + TEXTURE_WORDS + 2);
	a5xx_emit(a5xx_packet7(CP_LOAD_STATE4, 3 + SAMPLER_WORDS));
	a5xx_emit(LOAD_STATE(BLOCK_FS_TEXTURE, SOURCE_DIRECT, 1));
	a5xx_emit(TYPE_SHADER);
	a5xx_emit(0);
	for (unsigned i = 0; i < SAMPLER_WORDS; i++)
		a5xx_emit(sampler[i]);
	a5xx_emit(a5xx_packet7(CP_LOAD_STATE4, 3 + TEXTURE_WORDS));
	a5xx_emit(LOAD_STATE(BLOCK_FS_TEXTURE, SOURCE_DIRECT, 1));
	a5xx_emit(TYPE_CONSTANTS);
	a5xx_emit(0);
	for (unsigned i = 0; i < TEXTURE_WORDS; i++)
		a5xx_emit(texture[i]);
	a5xx_emit_reg(TPL1_FS_TEX_COUNT, 1);
}

void a5xx_draw_invalidate_textures(void)
{
	sync_state();
	a5xx_ring_reserve(8);
	emit_wait_idle();
	emit_regs(UCHE_CACHE_INVALIDATE_MIN_LO, 0, 0, 0, 0, UCHE_INVALIDATE_ALL);
	emit_wait_idle();
}

void a5xx_draw_blend(bool premultiplied_over)
{
	sync_state();
	a5xx_ring_reserve(7);
	emit_regs(RB_MRT_CONTROL(0), MRT_COPY | (premultiplied_over ? MRT_BLEND : 0),
		  premultiplied_over ? FACTORS_SOURCE_OVER : FACTORS_COPY);
	a5xx_emit_reg(SP_BLEND_CNTL, SP_BLEND_ALWAYS | premultiplied_over);
	a5xx_emit_reg(RB_BLEND_CNTL, RB_BLEND_ALL_SAMPLES | premultiplied_over);
}

void a5xx_draw_triangles(uint32_t vbo_addr, unsigned stride, unsigned nattrs,
			 const uint8_t *attr_ncomp, unsigned nverts)
{
	static const uint8_t formats[] = { 0, 74, 103, 116, 130 };
	const struct gpu_shader *vertex = vertex_shader;
	if (!vertex || nattrs != vertex->nattr) {
		log_printf("gpu: draw of %u attributes without a program for them\n", nattrs);
		return;
	}
	a5xx_ring_reserve(12 + GPU_MAX_ATTRS * 10);
	for (unsigned i = 0, offset = 0; i < nattrs; offset += attr_ncomp[i] * 4u, i++) {
		emit_regs(VFD_FETCH(i), vbo_addr + phys_offset + offset, 0,
			  stride * nverts - offset, stride);
		emit_regs(VFD_DECODE(i), VFD_DECODE_FLOAT((uint32_t)formats[attr_ncomp[i]]) | i, 1);
		a5xx_emit_reg(VFD_DEST_CNTL(i),
			      vertex->attr[i].compmask | (uint32_t)vertex->attr[i].regid << 4);
	}
	a5xx_emit_reg(VFD_CONTROL_0, nattrs);
	emit_zeros(VFD_INDEX_OFFSET, 2);
	a5xx_emit_reg(RB_RENDER_CNTL, 0x8);
	a5xx_emit_reg(GRAS_SC_CNTL, 0x8);
	a5xx_emit(a5xx_packet7(CP_DRAW_INDX_OFFSET, 3));
	a5xx_emit(DRAW_TRIANGLES);
	a5xx_emit(1);
	a5xx_emit(nverts);
	drawn = true;
}

void a5xx_draw_submit(void)
{
	a5xx_ring_reserve(12);
	emit_event_write(EVENT_CCU_FLUSH_COLOR_TS, SCRATCH_FLUSHED, ++seqno);
	emit_wait_idle();
	emit_event_write(EVENT_CACHE_FLUSH_TS, SCRATCH_FENCE, seqno);
	emit_wait_idle();
	a5xx_ring_kick();
	drawn = false;
}

bool a5xx_draw_wait(void)
{
	return a5xx_fence_wait(seqno);
}
