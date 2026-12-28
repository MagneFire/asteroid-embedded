/* The V3D's frames against a fake that bins, renders and runs the QPU shaders as the hardware
 * is documented to: the shaders' encodings and the rules they must keep, the lists' bytes, the
 * vertex and texture parameters, and frames compared with what soft.c draws. */
#include "vc4_fake.h"

static bool reads_a(const struct qpu *q, unsigned r)
{
	return q->raddr_a == r;
}

static bool reads_b(const struct qpu *q, unsigned r)
{
	return q->sig != SIG_IMM && q->raddr_b == r;
}

static bool uses_mux(const struct qpu *q, unsigned m)
{
	return (q->op_add && (q->add_a == m || q->add_b == m)) ||
	       (q->op_mul && (q->mul_a == m || q->mul_b == m));
}

static bool writes(const struct qpu *q, unsigned w)
{
	return q->waddr_add == w || q->waddr_mul == w;
}

static bool is_tlb(const struct qpu *q)
{
	return (q->waddr_add >= 43 && q->waddr_add <= 47) ||
	       (q->waddr_mul >= 43 && q->waddr_mul <= 47) || q->sig == SIG_COLOR_LOAD ||
	       q->sig == SIG_WAIT;
}

/* The rules of the reference guide (as Mesa's vc4_qpu_validate.c and Linux's shader validator
 * quote them) that these shaders could break. */
static void rules(const char *name, const uint64_t *code, unsigned n, unsigned varyings,
		  unsigned uniforms)
{
	int end = -1, wait = -1, first_tlb = -1;
	unsigned vary_reads = 0, unif_reads = 0, r4_loaded = 0;
	bool r5_valid = false;

	for (unsigned i = 0; i < n; i++) {
		struct qpu q = decode(code[i]);
		bool bad = false;
#define RULE(x)                                              \
	do {                                                 \
		if (!(x)) {                                  \
			printf("%s[%u]: %s\n", name, i, #x); \
			failures++;                          \
			bad = true;                          \
		}                                            \
	} while (0)
		if (q.sig == SIG_END) {
			RULE(end < 0);
			end = (int)i;
		}
		if (q.sig == SIG_WAIT && wait < 0)
			wait = (int)i;
		if (is_tlb(&q) && first_tlb < 0)
			first_tlb = (int)i;
		RULE(q.sig == SIG_NONE || q.sig == SIG_END || q.sig == SIG_WAIT ||
		     q.sig == SIG_UNLOCK || q.sig == SIG_COLOR_LOAD || q.sig == SIG_TMU0 ||
		     q.sig == SIG_IMM);
		RULE(!q.sf);
		RULE(q.pm || (!q.pack && !q.unpack));
		RULE(q.op_add || q.waddr_add == W_NOP);
		RULE(q.op_mul || q.waddr_mul == W_NOP);
		RULE((q.cond_add == 1) == (q.waddr_add != W_NOP));
		RULE((q.cond_mul == 1) == (q.waddr_mul != W_NOP));
		RULE(!(reads_a(&q, R_UNIF) && reads_b(&q, R_UNIF)));
		RULE(!(reads_a(&q, R_VARY) && reads_b(&q, R_VARY)));
		RULE(!(q.waddr_add >= W_SFU && q.waddr_add < W_TMU0_S) &&
		     !(q.waddr_mul >= W_SFU && q.waddr_mul < W_TMU0_S));
		/* "A scoreboard wait must not occur in the first two instructions." */
		RULE(i >= 2 || !is_tlb(&q));
		/* r4 and r5 hold what an earlier instruction loaded. */
		RULE(!uses_mux(&q, 4) || r4_loaded);
		RULE(!uses_mux(&q, 5) || r5_valid);
		if (end >= 0) {
			/* "The last three instructions ... must not do varyings read, uniforms read
			 * or any kind of VPM, VDR, or VDW read or write", nor touch address 14. */
			RULE(!reads_a(&q, R_UNIF) && !reads_b(&q, R_UNIF));
			RULE(!reads_a(&q, R_VARY) && !reads_b(&q, R_VARY));
			RULE(!(q.waddr_add >= W_VPM && q.waddr_add <= W_VPM_ADDR) &&
			     !(q.waddr_mul >= W_VPM && q.waddr_mul <= W_VPM_ADDR));
			RULE(!(q.waddr_add >= W_TMU0_S && q.waddr_add <= W_TMU1_B) &&
			     !(q.waddr_mul >= W_TMU0_S && q.waddr_mul <= W_TMU1_B));
			RULE(!reads_a(&q, 14) && !reads_b(&q, 14) && q.waddr_add != 14 &&
			     q.waddr_mul != 14);
			RULE(q.sig != SIG_TMU0 && q.sig != SIG_COLOR_LOAD);
		}
		if ((int)i == end) {
			/* "The Thread End instruction must not write to either physical regfile." */
			RULE(q.waddr_add >= 32 && q.waddr_mul >= 32);
			/* No implicit scoreboard wait in the program end. */
			RULE(!is_tlb(&q) || (wait >= 0 && wait < (int)i));
		}
		RULE((q.sig == SIG_UNLOCK) == (i == n - 1));
		if (i == n - 1)
			RULE(!writes(&q, W_TLB_Z) && !writes(&q, W_TLB_COLOR) &&
			     !writes(&q, W_TLB_COLOR_MS));
		/* "An instruction must not read from a location in physical regfile A or B that
		 * was written to by the previous instruction." */
		if (i + 1 < n) {
			struct qpu next = decode(code[i + 1]);
			unsigned wa = q.ws ? q.waddr_mul : q.waddr_add;
			unsigned wb = q.ws ? q.waddr_add : q.waddr_mul;
			RULE(wa >= 32 || !reads_a(&next, wa));
			RULE(wb >= 32 || !reads_b(&next, wb));
		}
		vary_reads += reads_a(&q, R_VARY) + reads_b(&q, R_VARY);
		unif_reads += reads_a(&q, R_UNIF) + reads_b(&q, R_UNIF) +
			      (writes(&q, W_TMU0_S) || writes(&q, W_TMU0_T));
		r5_valid = reads_a(&q, R_VARY) || reads_b(&q, R_VARY);
		r4_loaded += q.sig == SIG_TMU0 || q.sig == SIG_COLOR_LOAD;
		if (bad)
			printf("  %016llx\n", (unsigned long long)code[i]);
#undef RULE
	}
	CHECK(end == (int)n - 3);
	CHECK(wait >= 2 && wait == first_tlb);
	CHECK(vary_reads == varyings);
	CHECK(unif_reads == uniforms);
}

static void shaders_keep_the_rules(void)
{
	/* Words of a known-good hand-assembled V3D shader: fadd r0, r0, r5; mov r1, vary; sbwait /
	 * fadd r2, r2, r5; mov r3.8a, r0 / mov r0, vary; mov r3.8d, 1.0 / mov tlbc, r3; thrend /
	 * nop / nop; sbdone. */
	CHECK(VC4_QPU(VC4_SIG_WAIT_FOR_SCOREBOARD,
		      VC4_QPU_ADD(VC4_A_FADD, VC4_W_R0, VC4_MUX_R0, VC4_MUX_R5),
		      VC4_QPU_MUL(VC4_M_V8MIN, VC4_W_R1, VC4_MUX_A, VC4_MUX_A), VC4_R_VARY,
		      VC4_R_NOP) == 0x40024821818e7176ull);
	CHECK(VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD(VC4_A_FADD, VC4_W_R2, VC4_MUX_R2, VC4_MUX_R5),
		      VC4_QPU_MUL(VC4_M_V8MIN, VC4_W_R3, VC4_MUX_R0, VC4_MUX_R0) |
			      VC4_QPU_PACK(VC4_PACK_8A),
		      VC4_R_NOP, VC4_R_NOP) == 0x114248a3819e7540ull);
	CHECK(VC4_QPU(VC4_SIG_SMALL_IMM, VC4_QPU_ADD(VC4_A_OR, VC4_W_R0, VC4_MUX_A, VC4_MUX_A),
		      VC4_QPU_MUL(VC4_M_V8MIN, VC4_W_R3, VC4_MUX_B, VC4_MUX_B) |
			      VC4_QPU_PACK(VC4_PACK_8D),
		      VC4_R_VARY, VC4_IMM_1_0) == 0xd1724823958e0dbfull);
	CHECK(VC4_QPU(VC4_SIG_PROG_END,
		      VC4_QPU_ADD(VC4_A_OR, VC4_W_TLB_COLOR_ALL, VC4_MUX_R3, VC4_MUX_R3),
		      VC4_QPU_MUL_NOP, VC4_R_NOP, VC4_R_NOP) == 0x30020ba7159e76c0ull);
	CHECK(VC4_QPU_NOP(VC4_SIG_NONE) == 0x100009e7009e7000ull);
	CHECK(VC4_QPU_NOP(VC4_SIG_SCOREBOARD_UNLOCK) == 0x500009e7009e7000ull);
	struct qpu q = decode(VC4_QPU_UNPACK_R4(VC4_UNPACK_R4_8C));
	CHECK(q.pm && q.unpack == 6 && !q.pack);

	CHECK(ARRAY_SIZE(vc4_fs_color) == 11);
	CHECK(ARRAY_SIZE(vc4_fs_color_blend) == 13);
	CHECK(ARRAY_SIZE(vc4_fs_tex_alpha) == 12);
	CHECK(ARRAY_SIZE(vc4_fs_tex_alpha_blend) == 15);
	rules("color", vc4_fs_color, ARRAY_SIZE(vc4_fs_color), 4, 0);
	rules("color_blend", vc4_fs_color_blend, ARRAY_SIZE(vc4_fs_color_blend), 4, 0);
	rules("tex_alpha", vc4_fs_tex_alpha, ARRAY_SIZE(vc4_fs_tex_alpha), 2, 3);
	rules("tex_alpha_blend", vc4_fs_tex_alpha_blend, ARRAY_SIZE(vc4_fs_tex_alpha_blend), 2, 3);
	/* The alpha uniform is read before the TMU takes P0 and P1. */
	CHECK(decode(vc4_fs_tex_alpha[0]).raddr_b == R_UNIF);
	CHECK(decode(vc4_fs_tex_alpha[2]).waddr_add == W_TMU0_T);
	CHECK(decode(vc4_fs_tex_alpha[3]).waddr_add == W_TMU0_S);
	/* The tile buffer is only touched after the TMU coordinates are in. */
	CHECK(decode(vc4_fs_tex_alpha_blend[3]).sig == SIG_WAIT);
}

static void selftest(void)
{
	CHECK(vc4_draw_selftest());
	CHECK(strstr(lastlog, "draw self-test ok"));
	CHECK(bin.ndraws == 4 && bin.tiles_x == 2 && bin.tiles_y == 2);
	uint32_t *px = frame_px(VC4_SCRATCH_OFF);
	CHECK((px[10 * SIZE + 100] & 0xffffff) == 0xff8040);
	CHECK((px[30 * SIZE + 4] & 0xffffff) == 0x8040a0);
	CHECK((px[100 * SIZE + 10] & 0xffffff) == 0x000080);
	CHECK(px[100 * SIZE + 100] == 0xff000000u);
}

static void lists(void)
{
	struct gpu_target t = target_at(VC4_FRAME, 300);
	/* clang-format off */
	static const float tri[24] = {
		-1, 1,  0, 1, 0.25f, 0.5f, 0.75f, 1,
		1,  -1, 0, 1, 9,     9,    9,     9,
		0,  0,  0, 1, 9,     9,    9,     9,
	};
	/* clang-format on */
	struct gpu_rect part = { 16, 8, 32, 16 };

	vc4_draw_begin(&t);
	CHECK(vc4_draw_triangles(tri, 8, 3, false));
	CHECK(vc4_draw_quads(vc4_pa(TEXTURE), TEX, TEX, 5, 7, 0.5f, true, &part, 1, 1.0f, 0.0f));
	CHECK(frame.bcl == VC4_BCL_OFF + 37 + 2 * 15);

	const uint8_t *b = vc4_ptr(VC4_BCL_OFF);
	CHECK(b[0] == VC4_PACKET_TILE_BINNING_MODE_CONFIG);
	CHECK(rd32(b + 1) == GPU_BASE + VC4_TILE_ALLOC_OFF && rd32(b + 5) == VC4_TILE_ALLOC_SIZE);
	CHECK(rd32(b + 9) == GPU_BASE + VC4_TSDA_OFF);
	CHECK(b[13] == 5 && b[14] == 5 && b[15] == 0x44);
	CHECK(b[16] == VC4_PACKET_START_TILE_BINNING);
	CHECK(b[17] == VC4_PACKET_PRIMITIVE_LIST_FORMAT && b[18] == 0x12);
	CHECK(b[19] == VC4_PACKET_CLIP_WINDOW && rd32(b + 20) == 0 && rd16(b + 24) == 300 &&
	      rd16(b + 26) == 300);
	CHECK(b[28] == VC4_PACKET_VIEWPORT_OFFSET && rd32(b + 29) == 0);
	CHECK(b[33] == VC4_PACKET_CONFIGURATION_BITS && b[34] == 0x03 && b[35] == 0x70 &&
	      b[36] == 0x00);
	CHECK(b[37] == VC4_PACKET_NV_SHADER_STATE && rd32(b + 38) == GPU_BASE + VC4_RECORD_OFF);
	CHECK(b[42] == VC4_PACKET_GL_ARRAY_PRIMITIVE && b[43] == 4 && rd32(b + 44) == 3 &&
	      rd32(b + 48) == 0);
	CHECK(b[52] == VC4_PACKET_NV_SHADER_STATE &&
	      rd32(b + 53) == GPU_BASE + VC4_RECORD_OFF + 16);
	CHECK(b[57] == VC4_PACKET_GL_ARRAY_PRIMITIVE && rd32(b + 59) == 6);

	/* The records, 16-byte aligned, and the shaders, 8-byte aligned. */
	const uint32_t *r = vc4_ptr(VC4_RECORD_OFF);
	CHECK(r[0] == (0x01u | 28u << 8 | 0u << 16 | 4u << 24));
	CHECK(r[1] == shader_pa[FS_COLOR] && !(r[1] & 7) && r[1] == GPU_BASE + VC4_QPU_OFF);
	CHECK(r[3] == GPU_BASE + VC4_VERTEX_OFF);
	CHECK(r[4] == (0x01u | 20u << 8 | 3u << 16 | 2u << 24));
	CHECK(r[5] == shader_pa[FS_TEX_BLEND] && !(r[5] & 7));
	CHECK(r[6] == GPU_BASE + VC4_UNIFORM_OFF && !(r[7] & 15));
	for (unsigned i = 0; i < FS_COUNT; i++) {
		CHECK(!(shader_pa[i] & 7));
		CHECK(!memcmp(at(shader_pa[i]), shaders[i].code, shaders[i].count * 8));
	}
	CHECK(shader_pa[FS_TEX_BLEND] + 15 * 8 <= GPU_BASE + VC4_QPU_OFF + VC4_QPU_SIZE);

	/* The uniforms: alpha, then P0 and P1 of an RGBA32R raster texture, nearest, clamped. */
	const uint32_t *u = vc4_ptr(VC4_UNIFORM_OFF);
	CHECK(u[0] == as_bits(0.5f));
	CHECK(u[1] == GPU_BASE + TEXTURE);
	CHECK(u[2] == (0x80000000u | TEX << 20 | TEX << 8 | 0x80 | 0x10 | 0x4 | 0x1));

	/* The colour vertices: pixels in 12.4, z 0, 1/Wc 1, the first vertex's colour. */
	const uint32_t *v = vc4_ptr(VC4_VERTEX_OFF);
	CHECK(v[0] == 0 && v[1] == as_bits(0.0f) && v[2] == as_bits(1.0f));
	CHECK(v[3] == as_bits(0.25f) && v[4] == as_bits(0.5f) && v[5] == as_bits(0.75f) &&
	      v[6] == as_bits(1.0f));
	CHECK(v[7] == (4800u | 4800u << 16) && v[10] == as_bits(0.25f) && v[13] == as_bits(1.0f));
	CHECK(v[14] == (2400u | 2400u << 16) && v[17] == as_bits(0.25f));

	/* The texture vertices: the part's corners at (5, 7), texels over the texture's size. */
	const uint32_t *tv = vc4_ptr(VC4_VERTEX_OFF + 96);
	CHECK(tv[0] == (21u * 16 | 15u * 16 << 16) && tv[3] == as_bits(0.25f) &&
	      tv[4] == as_bits(0.125f));
	CHECK(tv[5] == (53u * 16 | 15u * 16 << 16) && tv[8] == as_bits(0.75f));
	CHECK(tv[10] == (53u * 16 | 31u * 16 << 16) && tv[13] == as_bits(0.75f) &&
	      tv[14] == as_bits(0.375f));
	CHECK(tv[25] == (21u * 16 | 31u * 16 << 16) && tv[28] == as_bits(0.25f));

	uint32_t ct0 = binned_lists;
	CHECK(vc4_draw_end());
	CHECK(binned_lists == ct0 + 1);
	CHECK(b[67] == VC4_PACKET_INCREMENT_SEMAPHORE && b[68] == VC4_PACKET_FLUSH);
	CHECK(REG(V3D_CT0CA) == GPU_BASE + VC4_BCL_OFF &&
	      REG(V3D_CT0EA) == GPU_BASE + VC4_BCL_OFF + 69);

	/* The render list: clear, then each tile's coordinates, its list and a store; the first
	 * waits for the binner. */
	const uint8_t *rcl = vc4_ptr(VC4_RCL_OFF);
	CHECK(REG(V3D_CT1EA) - REG(V3D_CT1CA) == 35 + 25 * 9 + 1);
	CHECK(rcl[0] == VC4_PACKET_CLEAR_COLORS && rd32(rcl + 1) == 0xff000000u &&
	      rd32(rcl + 5) == 0xff000000u);
	CHECK(rcl[24] == VC4_PACKET_TILE_RENDERING_MODE_CONFIG && rd32(rcl + 25) == t.base &&
	      rd16(rcl + 29) == 300 && rd16(rcl + 31) == 300 && rd16(rcl + 33) == 4);
	CHECK(rcl[35] == VC4_PACKET_TILE_COORDINATES && rcl[38] == VC4_PACKET_WAIT_ON_SEMAPHORE &&
	      rcl[39] == VC4_PACKET_BRANCH_TO_SUB_LIST &&
	      rd32(rcl + 40) == GPU_BASE + VC4_TILE_ALLOC_OFF &&
	      rcl[44] == VC4_PACKET_STORE_MS_TILE_BUFFER);
	const uint8_t *t7 = rcl + 45 + 6 * 9;
	CHECK(t7[0] == VC4_PACKET_TILE_COORDINATES && t7[1] == 2 && t7[2] == 1 &&
	      t7[3] == VC4_PACKET_BRANCH_TO_SUB_LIST &&
	      rd32(t7 + 4) == GPU_BASE + VC4_TILE_ALLOC_OFF + 7 * 32);
	CHECK(rcl[35 + 25 * 9] == VC4_PACKET_STORE_MS_TILE_BUFFER_AND_EOF);
	CHECK(bin.config[1] == 0x70);
	/* The frame ran over the scratch the texture is in. */
	fill_texture();
}

static void positions(void)
{
	CHECK(fixed_12_4(10.3f) == 165);
	CHECK(fixed_12_4(-10.3f) == -165);
	CHECK(fixed_12_4(-0.01f) == 0);
	CHECK(fixed_12_4(2047.9f) == 32766);
	CHECK(fixed_12_4(5000.0f) == 32767 && fixed_12_4(-5000.0f) == -32768);

	/* A turned quad: a quarter turn clockwise takes the top-left corner of a 128-pixel target
	 * to its top-right. */
	struct gpu_target t = target_at(VC4_FRAME, SIZE);
	struct gpu_rect whole = { 0, 0, TEX, TEX };
	vc4_draw_begin(&t);
	CHECK(vc4_draw_quads(vc4_pa(TEXTURE), TEX, TEX, 0, 0, 1.0f, false, &whole, 1, 0.0f, 1.0f));
	const uint32_t *v = vc4_ptr(VC4_VERTEX_OFF);
	CHECK(v[0] == 2048u);
	CHECK(v[5] == (2048u | 1024u << 16));
	CHECK(v[10] == (1024u | 1024u << 16));
	CHECK(vc4_draw_end());
	uint32_t *px = frame_px(VC4_FRAME), *tex = vc4_ptr(TEXTURE);
	bool turned = true;
	for (int y = 0; y < TEX; y++)
		for (int x = TEX; x < SIZE; x++)
			turned &= (px[y * SIZE + x] & 0xffffff) ==
				  ((tex[y + (127 - x) * TEX] & 0xff) << 16 |
				   (tex[y + (127 - x) * TEX] & 0xff00) |
				   (tex[y + (127 - x) * TEX] >> 16 & 0xff));
	CHECK(turned);
	CHECK(px[100 * SIZE + 10] == 0xff000000u);
}

/* An opaque mesh drawn the same as soft.c draws it: the same pixels, y the same way up. */
static void same_as_soft(void)
{
	float *vbo = vc4_ptr(VBO);
	struct gpu_target tv = target_at(VC4_FRAME, SIZE), ts = target_at(SOFT_FRAME, SIZE);
	const uint8_t ncomp[2] = { 4, 4 };

	unsigned n = mesh(vbo, false);
	soft_draw_begin(&ts);
	soft_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, n);
	vc4_draw_begin(&tv);
	CHECK(vc4_draw_triangles(vbo, 8, n, false));
	CHECK(vc4_draw_end());
	unsigned d = differing(1);
	CHECK(d * 100 < SIZE * SIZE);
}

static void blended_like_soft(void)
{
	float *vbo = vc4_ptr(VBO);
	struct gpu_target tv = target_at(VC4_FRAME, SIZE), ts = target_at(SOFT_FRAME, SIZE);
	const uint8_t ncomp[2] = { 4, 4 };
	unsigned n = mesh(vbo, false);
	unsigned m = mesh(vbo + n * 8, true);

	soft_draw_begin(&ts);
	soft_draw_triangles(vc4_pa(VBO), 32, 2, ncomp, n);
	soft_draw_blend(true);
	soft_draw_triangles(vc4_pa(VBO) + n * 32, 32, 2, ncomp, m);

	/* Parts of a layer over that, faded, and part of it unfaded at the frame's edge. */
	uint32_t *tex = vc4_ptr(TEXTURE);
	struct gpu_rect parts[2] = { { 4, 4, 24, 40 }, { 40, -8, 40, 30 } };
	soft_draw_layer_parts(vc4_pa(TEXTURE), TEX, TEX, TEX * 4, 50, 30, 0.6f, parts, 2);
	soft_draw_layer_parts(vc4_pa(TEXTURE), TEX, TEX, TEX * 4, -20, 90, 1.0f, parts, 1);

	vc4_draw_begin(&tv);
	CHECK(vc4_draw_triangles(vbo, 8, n, false));
	CHECK(vc4_draw_triangles(vbo + n * 8, 8, m, true));
	CHECK(vc4_draw_quads(vc4_pa(TEXTURE), TEX, TEX, 50, 30, 0.6f, true, parts, 2, 1.0f, 0.0f));
	CHECK(vc4_draw_quads(vc4_pa(TEXTURE), TEX, TEX, -20, 90, 1.0f, true, parts, 1, 1.0f, 0.0f));
	CHECK(vc4_draw_end());
	unsigned d = differing(3);
	CHECK(d * 50 < SIZE * SIZE);

	/* An opaque layer is written as it is, R and B swapped into the frame's order. */
	struct gpu_rect whole = { 0, 0, TEX, TEX };
	vc4_draw_begin(&tv);
	CHECK(vc4_draw_quads(vc4_pa(TEXTURE), TEX, TEX, 10, 20, 1.0f, false, &whole, 1, 1.0f,
			     0.0f));
	CHECK(vc4_draw_end());
	uint32_t *px = frame_px(VC4_FRAME), t = tex[5 * TEX + 7];
	CHECK(px[25 * SIZE + 17] == ((t & 0xff00ff00u) | (t & 0xff) << 16 | (t >> 16 & 0xff)));
	CHECK(px[19 * SIZE + 17] == 0xff000000u && px[25 * SIZE + 74] == 0xff000000u);
}

static void refusals_fall_back(void)
{
	struct gpu_target t = target_at(VC4_FRAME, SIZE);
	/* clang-format off */
	static const float tri[24] = {
		-1, 1,  0, 1, 1, 1, 1, 1,
		1,  1,  0, 1, 0, 0, 0, 0,
		-1, -1, 0, 1, 0, 0, 0, 0,
	};
	/* clang-format on */
	struct gpu_rect whole = { 0, 0, TEX, TEX };
	uint32_t lists = binned_lists + rendered_lists;

	/* Nothing is drawn outside a frame. */
	CHECK(!vc4_draw_triangles(tri, 8, 3, false));
	CHECK(!vc4_draw_end());

	t.pitch_bytes += 64;
	vc4_draw_begin(&t);
	CHECK(!vc4_draw_triangles(tri, 8, 3, false));
	CHECK(!vc4_draw_end());
	t = target_at(VC4_FRAME, SIZE);
	t.base += 4;
	vc4_draw_begin(&t);
	CHECK(!vc4_draw_end());
	t = target_at(VC4_FRAME, SIZE);
	t.rgba = true;
	vc4_draw_begin(&t);
	CHECK(!vc4_draw_end());
	t = target_at(VC4_FRAME, 640);
	vc4_draw_begin(&t);
	CHECK(!vc4_draw_end());

	t = target_at(VC4_FRAME, SIZE);
	vc4_draw_begin(&t);
	CHECK(!vc4_draw_triangles(tri, 4, 3, false));
	CHECK(!vc4_draw_end());
	vc4_draw_begin(&t);
	CHECK(!vc4_draw_quads(vc4_pa(TEXTURE) + 64, TEX, TEX, 0, 0, 1.0f, false, &whole, 1, 1, 0));
	CHECK(!vc4_draw_end());
	vc4_draw_begin(&t);
	CHECK(!vc4_draw_quads(vc4_pa(TEXTURE), 4096, TEX, 0, 0, 1.0f, false, &whole, 1, 1, 0));
	CHECK(!vc4_draw_end());
	CHECK(binned_lists + rendered_lists == lists);

	/* Faded out, or clipped away, a layer draws nothing and the frame goes on. */
	struct gpu_rect outside = { TEX, 0, 8, 8 };
	vc4_draw_begin(&t);
	CHECK(vc4_draw_quads(vc4_pa(TEXTURE), TEX, TEX, 0, 0, 0.0f, true, &whole, 1, 1, 0));
	CHECK(vc4_draw_quads(vc4_pa(TEXTURE), TEX, TEX, 0, 0, 1.0f, true, &outside, 1, 1, 0));
	CHECK(vc4_draw_triangles(tri, 8, 2, false));
	CHECK(frame.bcl == VC4_BCL_OFF + 37);
	CHECK(vc4_draw_end());

	/* Non-4-pixel-aligned widths are refused (hardware rounds linear/raster rows to 4 px). */
	struct gpu_target odd_w = { vc4_pa(VC4_FRAME), 17, 16, 17 * 4, false };
	vc4_draw_begin(&odd_w);
	CHECK(vc4_draw_is_refused() && !vc4_draw_end());
	struct gpu_rect odd_part = { 0, 0, 17, 16 };
	vc4_draw_begin(&t);
	CHECK(!vc4_draw_quads(vc4_pa(TEXTURE), 17, 16, 0, 0, 1.0f, true, &odd_part, 1, 1.0f, 0.0f));
	CHECK(vc4_draw_is_refused() && !vc4_draw_end());

	/* Lists full: the frame is refused when the records run out. */
	vc4_draw_begin(&t);
	unsigned drawn = 0;
	while (vc4_draw_triangles(tri, 8, 3, false))
		drawn++;
	CHECK(drawn == VC4_RECORD_SIZE / NV_RECORD_BYTES);
	CHECK(!vc4_draw_end());

	/* A shader the fake cannot run stands for the V3D failing: the frame is not drawn. */
	vc4_draw_begin(&t);
	CHECK(vc4_draw_triangles(tri, 8, 3, false));
	uint32_t *code = at(shader_pa[FS_COLOR]);
	uint32_t keep = code[1];
	code[1] = 0xf0000000u;
	CHECK(!vc4_draw_end());
	code[1] = keep;
	vc4_draw_begin(&t);
	CHECK(vc4_draw_triangles(tri, 8, 3, false));
	CHECK(vc4_draw_end());
}

int main(void)
{
	vc4_host_pool = aligned_alloc(4096, GPU_SIZE);
	memset(vc4_host_pool, 0, GPU_SIZE);
	gpu_host_base = (uintptr_t)vc4_host_pool - GPU_BASE;
	fill_texture();

	shaders_keep_the_rules();
	struct gpu_target t = target_at(VC4_FRAME, SIZE);
	vc4_draw_begin(&t);
	CHECK(!vc4_draw_end());
	CHECK(strstr(lastlog, "no shaders"));
	CHECK(vc4_init());
	selftest();
	lists();
	positions();
	same_as_soft();
	blended_like_soft();
	refusals_fall_back();
	vc4_suspend();
	CHECK(!vc4_draw_selftest());
	free(vc4_host_pool);
	if (failures) {
		printf("%d failures\n", failures);
		return 1;
	}
	printf("vc4_draw: ok\n");
	return 0;
}
