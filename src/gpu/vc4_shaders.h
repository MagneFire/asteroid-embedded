/* The V3D's fragment shaders for composing a frame, as QPU instructions. Field positions and
 * numbers are those of Linux's vc4_qpu_defines.h. All four run single threaded, keep their
 * values in the accumulators only (so no register file read follows its write), and write the
 * tile buffer as bytes B, G, R, A, which the linear RGBA8888 store puts in memory in that
 * order: XRGB8888.
 *
 * A varying read returns the varying less its value at the triangle's first vertex, which
 * lands in r5 for the next instruction; with 1/Wc at 1 for every vertex the shader only has
 * to add the two. A texture or tile buffer load signal puts its result in r4 for the next
 * instruction. Writes to a TMU take their parameters from the uniform stream, in the order of
 * the writes and of the shader's own uniform reads. */
#ifndef GPU_VC4_SHADERS_H
#define GPU_VC4_SHADERS_H
#include <stdint.h>

enum vc4_qpu_sig {
	VC4_SIG_NONE = 1,
	VC4_SIG_PROG_END = 3,
	VC4_SIG_WAIT_FOR_SCOREBOARD = 4,
	VC4_SIG_SCOREBOARD_UNLOCK = 5,
	VC4_SIG_COLOR_LOAD = 8,
	VC4_SIG_LOAD_TMU0 = 10,
	VC4_SIG_SMALL_IMM = 13
};

enum vc4_qpu_op_add {
	VC4_A_NOP = 0,
	VC4_A_FADD = 1,
	VC4_A_FSUB = 2,
	VC4_A_OR = 21,
	VC4_A_V8ADDS = 30
};

enum vc4_qpu_op_mul {
	VC4_M_NOP = 0,
	VC4_M_FMUL = 1,
	VC4_M_V8MULD = 3,
	VC4_M_V8MIN = 4
};

enum vc4_qpu_raddr {
	VC4_R_UNIF = 32,
	VC4_R_VARY = 35,
	VC4_R_NOP = 39
};

enum vc4_qpu_waddr {
	VC4_W_R0 = 32,
	VC4_W_R1 = 33,
	VC4_W_R2 = 34,
	VC4_W_R3 = 35,
	VC4_W_NOP = 39,
	VC4_W_TLB_COLOR_ALL = 46,
	VC4_W_TMU0_S = 56,
	VC4_W_TMU0_T = 57
};

/* An ALU operand: an accumulator, or what raddr_a or raddr_b read. */
enum vc4_qpu_mux {
	VC4_MUX_R0,
	VC4_MUX_R1,
	VC4_MUX_R2,
	VC4_MUX_R3,
	VC4_MUX_R4,
	VC4_MUX_R5,
	VC4_MUX_A,
	VC4_MUX_B
};

/* With PM set the pack field converts the mul ALU's float result in [0, 1] to an 8-bit colour,
 * saturated, into one byte of the destination (the others are kept) or all four; the unpack
 * field turns a byte of r4 into a float in [0, 1]. */
enum vc4_qpu_pack_mul {
	VC4_PACK_8888 = 3,
	VC4_PACK_8A = 4,
	VC4_PACK_8B = 5,
	VC4_PACK_8C = 6,
	VC4_PACK_8D = 7
};

enum vc4_qpu_unpack_r4 {
	VC4_UNPACK_R4_8A = 4,
	VC4_UNPACK_R4_8B = 5,
	VC4_UNPACK_R4_8C = 6,
	VC4_UNPACK_R4_8D = 7
};

#define VC4_COND_ALWAYS 1u
/* The small immediate 32 is the float 1.0. */
#define VC4_IMM_1_0 32u

#define VC4_QPU_PM           ((uint64_t)1 << 56)
#define VC4_QPU_PACK(p)      (VC4_QPU_PM | (uint64_t)(p) << 52)
#define VC4_QPU_UNPACK_R4(u) (VC4_QPU_PM | (uint64_t)(u) << 57)

#define VC4_QPU_ADD(op, w, a, b)                                                        \
	((uint64_t)VC4_COND_ALWAYS << 49 | (uint64_t)(w) << 38 | (uint64_t)(op) << 24 | \
	 (uint64_t)(a) << 9 | (uint64_t)(b) << 6)
#define VC4_QPU_ADD_NOP ((uint64_t)VC4_W_NOP << 38)
#define VC4_QPU_MUL(op, w, a, b)                                                        \
	((uint64_t)VC4_COND_ALWAYS << 46 | (uint64_t)(w) << 32 | (uint64_t)(op) << 29 | \
	 (uint64_t)(a) << 3 | (uint64_t)(b))
#define VC4_QPU_MUL_NOP ((uint64_t)VC4_W_NOP << 32)
/* raddr_b is the immediate when the signal is VC4_SIG_SMALL_IMM. */
#define VC4_QPU(sig, add, mul, raddr_a, raddr_b)                             \
	((uint64_t)(sig) << 60 | (add) | (mul) | (uint64_t)(raddr_a) << 18 | \
	 (uint64_t)(raddr_b) << 12)
#define VC4_QPU_NOP(sig) VC4_QPU(sig, VC4_QPU_ADD_NOP, VC4_QPU_MUL_NOP, VC4_R_NOP, VC4_R_NOP)

/* The program end and its two delay slots, the last of which gives the tile buffer back. */
#define VC4_QPU_END(add)                                                       \
	VC4_QPU(VC4_SIG_PROG_END, add, VC4_QPU_MUL_NOP, VC4_R_NOP, VC4_R_NOP), \
		VC4_QPU_NOP(VC4_SIG_NONE), VC4_QPU_NOP(VC4_SIG_SCOREBOARD_UNLOCK)

/* r0 to r3 the four varyings, in order. */
#define VC4_FS_VARYINGS_4                                                                        \
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD(VC4_A_OR, VC4_W_R0, VC4_MUX_A, VC4_MUX_A),             \
		VC4_QPU_MUL_NOP, VC4_R_VARY, VC4_R_NOP),                                         \
		VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD(VC4_A_FADD, VC4_W_R0, VC4_MUX_R0, VC4_MUX_R5), \
			VC4_QPU_MUL(VC4_M_V8MIN, VC4_W_R1, VC4_MUX_A, VC4_MUX_A), VC4_R_VARY,    \
			VC4_R_NOP),                                                              \
		VC4_QPU(VC4_SIG_WAIT_FOR_SCOREBOARD,                                             \
			VC4_QPU_ADD(VC4_A_FADD, VC4_W_R1, VC4_MUX_R1, VC4_MUX_R5),               \
			VC4_QPU_MUL(VC4_M_V8MIN, VC4_W_R2, VC4_MUX_A, VC4_MUX_A), VC4_R_VARY,    \
			VC4_R_NOP),                                                              \
		VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD(VC4_A_FADD, VC4_W_R2, VC4_MUX_R2, VC4_MUX_R5), \
			VC4_QPU_MUL(VC4_M_V8MIN, VC4_W_R3, VC4_MUX_A, VC4_MUX_A), VC4_R_VARY,    \
			VC4_R_NOP)

/* A float accumulator's colour into byte `pack` of r0 (V8MIN of a value with itself is a
 * move). */
#define VC4_QPU_PACK_R0(src, pack) \
	(VC4_QPU_MUL(VC4_M_V8MIN, VC4_W_R0, src, src) | VC4_QPU_PACK(pack))

/* (r, g, b, a) varyings, written as they are. */
static const uint64_t vc4_fs_color[] = {
	VC4_FS_VARYINGS_4,
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD(VC4_A_FADD, VC4_W_R3, VC4_MUX_R3, VC4_MUX_R5),
		VC4_QPU_PACK_R0(VC4_MUX_R0, VC4_PACK_8C), VC4_R_NOP, VC4_R_NOP),
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD_NOP, VC4_QPU_PACK_R0(VC4_MUX_R1, VC4_PACK_8B), VC4_R_NOP,
		VC4_R_NOP),
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD_NOP, VC4_QPU_PACK_R0(VC4_MUX_R2, VC4_PACK_8A), VC4_R_NOP,
		VC4_R_NOP),
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD_NOP, VC4_QPU_PACK_R0(VC4_MUX_R3, VC4_PACK_8D), VC4_R_NOP,
		VC4_R_NOP),
	VC4_QPU_END(VC4_QPU_ADD(VC4_A_OR, VC4_W_TLB_COLOR_ALL, VC4_MUX_R0, VC4_MUX_R0)),
};

/* Premultiplied (r, g, b, a) varyings over the tile buffer: r0 the source's bytes, r1 its
 * 1 - a in all four, the tile buffer's times that added on, saturated. */
static const uint64_t vc4_fs_color_blend[] = {
	VC4_FS_VARYINGS_4,
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD(VC4_A_FADD, VC4_W_R3, VC4_MUX_R3, VC4_MUX_R5),
		VC4_QPU_PACK_R0(VC4_MUX_R0, VC4_PACK_8C), VC4_R_NOP, VC4_R_NOP),
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD_NOP, VC4_QPU_PACK_R0(VC4_MUX_R1, VC4_PACK_8B), VC4_R_NOP,
		VC4_R_NOP),
	VC4_QPU(VC4_SIG_SMALL_IMM, VC4_QPU_ADD(VC4_A_FSUB, VC4_W_R1, VC4_MUX_B, VC4_MUX_R3),
		VC4_QPU_PACK_R0(VC4_MUX_R2, VC4_PACK_8A), VC4_R_NOP, VC4_IMM_1_0),
	VC4_QPU(VC4_SIG_COLOR_LOAD, VC4_QPU_ADD_NOP, VC4_QPU_PACK_R0(VC4_MUX_R3, VC4_PACK_8D),
		VC4_R_NOP, VC4_R_NOP),
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD_NOP,
		VC4_QPU_MUL(VC4_M_V8MIN, VC4_W_R1, VC4_MUX_R1, VC4_MUX_R1) |
			VC4_QPU_PACK(VC4_PACK_8888),
		VC4_R_NOP, VC4_R_NOP),
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD_NOP,
		VC4_QPU_MUL(VC4_M_V8MULD, VC4_W_R2, VC4_MUX_R4, VC4_MUX_R1), VC4_R_NOP, VC4_R_NOP),
	VC4_QPU_END(VC4_QPU_ADD(VC4_A_V8ADDS, VC4_W_TLB_COLOR_ALL, VC4_MUX_R0, VC4_MUX_R2)),
};

/* (u, v) varyings sample texture unit 0 into r4; the uniforms are alpha, then P0 and P1 of
 * the texture, which the T and S writes take. r2 is alpha. */
#define VC4_FS_SAMPLE                                                                              \
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD(VC4_A_OR, VC4_W_R0, VC4_MUX_A, VC4_MUX_A),               \
		VC4_QPU_MUL(VC4_M_V8MIN, VC4_W_R2, VC4_MUX_B, VC4_MUX_B), VC4_R_VARY, VC4_R_UNIF), \
		VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD(VC4_A_FADD, VC4_W_R0, VC4_MUX_R0, VC4_MUX_R5),   \
			VC4_QPU_MUL(VC4_M_V8MIN, VC4_W_R1, VC4_MUX_A, VC4_MUX_A), VC4_R_VARY,      \
			VC4_R_NOP),                                                                \
		VC4_QPU(VC4_SIG_NONE,                                                              \
			VC4_QPU_ADD(VC4_A_FADD, VC4_W_TMU0_T, VC4_MUX_R1, VC4_MUX_R5),             \
			VC4_QPU_MUL_NOP, VC4_R_NOP, VC4_R_NOP),                                    \
		VC4_QPU(VC4_SIG_WAIT_FOR_SCOREBOARD,                                               \
			VC4_QPU_ADD(VC4_A_OR, VC4_W_TMU0_S, VC4_MUX_R0, VC4_MUX_R0),               \
			VC4_QPU_MUL_NOP, VC4_R_NOP, VC4_R_NOP),                                    \
		VC4_QPU_NOP(VC4_SIG_LOAD_TMU0)

/* Byte `from` of the texel (bytes R, G, B, A in memory) times alpha into byte `to` of `dst`. */
#define VC4_QPU_TEXEL_TIMES_ALPHA(dst, to, from)                                          \
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD_NOP,                                            \
		VC4_QPU_MUL(VC4_M_FMUL, dst, VC4_MUX_R4, VC4_MUX_R2) | VC4_QPU_PACK(to) | \
			VC4_QPU_UNPACK_R4(from),                                          \
		VC4_R_NOP, VC4_R_NOP)

#define VC4_FS_TEXEL_RGB                                                            \
	VC4_QPU_TEXEL_TIMES_ALPHA(VC4_W_R0, VC4_PACK_8A, VC4_UNPACK_R4_8C),         \
		VC4_QPU_TEXEL_TIMES_ALPHA(VC4_W_R0, VC4_PACK_8B, VC4_UNPACK_R4_8B), \
		VC4_QPU_TEXEL_TIMES_ALPHA(VC4_W_R0, VC4_PACK_8C, VC4_UNPACK_R4_8A)

/* A texel faded by alpha, written as it is. */
static const uint64_t vc4_fs_tex_alpha[] = {
	VC4_FS_SAMPLE,
	VC4_FS_TEXEL_RGB,
	VC4_QPU_TEXEL_TIMES_ALPHA(VC4_W_R0, VC4_PACK_8D, VC4_UNPACK_R4_8D),
	VC4_QPU_END(VC4_QPU_ADD(VC4_A_OR, VC4_W_TLB_COLOR_ALL, VC4_MUX_R0, VC4_MUX_R0)),
};

/* A premultiplied texel faded by alpha over the tile buffer, as vc4_fs_color_blend. */
static const uint64_t vc4_fs_tex_alpha_blend[] = {
	VC4_FS_SAMPLE,
	VC4_FS_TEXEL_RGB,
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD_NOP,
		VC4_QPU_MUL(VC4_M_FMUL, VC4_W_R3, VC4_MUX_R4, VC4_MUX_R2) |
			VC4_QPU_UNPACK_R4(VC4_UNPACK_R4_8D),
		VC4_R_NOP, VC4_R_NOP),
	VC4_QPU(VC4_SIG_SMALL_IMM, VC4_QPU_ADD(VC4_A_FSUB, VC4_W_R1, VC4_MUX_B, VC4_MUX_R3),
		VC4_QPU_PACK_R0(VC4_MUX_R3, VC4_PACK_8D), VC4_R_NOP, VC4_IMM_1_0),
	VC4_QPU(VC4_SIG_COLOR_LOAD, VC4_QPU_ADD_NOP,
		VC4_QPU_MUL(VC4_M_V8MIN, VC4_W_R1, VC4_MUX_R1, VC4_MUX_R1) |
			VC4_QPU_PACK(VC4_PACK_8888),
		VC4_R_NOP, VC4_R_NOP),
	VC4_QPU(VC4_SIG_NONE, VC4_QPU_ADD_NOP,
		VC4_QPU_MUL(VC4_M_V8MULD, VC4_W_R2, VC4_MUX_R4, VC4_MUX_R1), VC4_R_NOP, VC4_R_NOP),
	VC4_QPU_END(VC4_QPU_ADD(VC4_A_V8ADDS, VC4_W_TLB_COLOR_ALL, VC4_MUX_R0, VC4_MUX_R2)),
};
#endif
