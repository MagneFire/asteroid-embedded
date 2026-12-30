/* instrlen counts groups of 16 instructions, constlen is a multiple of 4. */
#ifndef A5XX_SHADERS_H
#define A5XX_SHADERS_H
#include "asteroid.h"
#include "gpu/draw.h"

/* clang-format off */
static const uint32_t a5xx_shader_a_vs[] = {
	0x00000000, 0x03000000,
};

static const uint32_t a5xx_shader_b_fs[] = {
	0x00000000, 0x202cc000,
	0x00000001, 0x202cc001,
	0x00000002, 0x202cc002,
	0x00000003, 0x202cc003,
	0x00000000, 0x03000000,
};

static const uint32_t a5xx_shader_c_vs[] = {
	0x00000000, 0x03000000,
};

static const uint32_t a5xx_shader_c_fs[] = {
	0x00002000, 0x47300002,
	0x00002001, 0x47300003,
	0x00002002, 0x47300004,
	0x00002003, 0x47308005,
	0x00000000, 0x03000000,
};

static const uint32_t a5xx_shader_d_vs[] = {
	0x00000000, 0x03000000,
};

static const uint32_t a5xx_shader_d_fs[] = {
	0x00002000, 0x47300002,
	0x00002001, 0x47308003,
	0x00000000, 0x00000500,
	0x00000005, 0xa0c01f04,
	0x00000000, 0x13000000,
};

static const uint32_t a5xx_shader_e_fs[] = {
	0x00002000, 0x47300002,
	0x00002001, 0x47308003,
	0x00000000, 0x00000500,
	0x00000005, 0xa0c01f04,
	0x10000004, 0x50780b08,
	0x00000000, 0x03000000,
};

static const uint32_t a5xx_shader_f_vs[] = {
	0x00000000, 0x03000000,
};

static const uint32_t a5xx_shader_f_fs[] = {
	0x00002004, 0x47300002,
	0x00002005, 0x47300003,
	0x00002000, 0x47300004,
	0x00002001, 0x47300005,
	0x00002002, 0x47300006,
	0x00002003, 0x47308007,
	0x00000000, 0x00000100,
	0x00000005, 0xa0c01f08,
	0x00040008, 0x50780b00,
	0x00000000, 0x03000000,
};

static const uint32_t a5xx_shader_g_vs[] = {
	0x10021000, 0x6384000c,
	0x10031001, 0x6384800d,
	0x00000000, 0x00000100,
	0x5004000c, 0x40100006,
	0x5005000d, 0x40100007,
	0x00000000, 0x03000000,
};

static const uint32_t a5xx_shader_g_fs[] = {
	0x00002007, 0x47300003,
	0x00002006, 0x47300002,
	0x00002004, 0x47300004,
	0x00002005, 0x47300005,
	0x00002000, 0x47300006,
	0x00002001, 0x47300007,
	0x00002002, 0x47300008,
	0x00002003, 0x47308009,
	0x50038003, 0x40100003,
	0x50028002, 0x40100002,
	0x28011004, 0x4010000b,
	0x00000000, 0x00000000,
	0x28000003, 0x40500003,
	0x28000002, 0x40500002,
	0x00000000, 0x00000100,
	0x00030003, 0x40700003,
	0x00000000, 0x00000000,
	0x00030002, 0x63810002,
	0x00000000, 0x00000500,
	0x00000002, 0x80d00002,
	0x00000002, 0x200cd00a,
	0x00000009, 0xa0c01f00,
	0x00000000, 0x00000200,
	0x400a000b, 0x4010040b,
	0x00060000, 0x50780b00,
	0x000b0000, 0x40700b04,
	0x00000000, 0x03000000,
};

static const struct gpu_shader a5xx_shaders[GPU_SHADERS] = {
	[GPU_SHADER_A_VS] = {
		.code = a5xx_shader_a_vs, .ndwords = ARRAY_SIZE(a5xx_shader_a_vs),
		.instrlen = 1, .constlen = 0, .max_reg = 0, .max_half_reg = -1,
		.nattr = 1, .attr = { { GPU_REG(0, 0), 0xf } },
		.pos_regid = GPU_REG(0, 0), .ij_regid = GPU_REG_NONE, .color_regid = GPU_REG_NONE,
	},
	[GPU_SHADER_B_FS] = {
		.code = a5xx_shader_b_fs, .ndwords = ARRAY_SIZE(a5xx_shader_b_fs),
		.instrlen = 1, .constlen = 4, .max_reg = 0, .max_half_reg = -1,
		.total_in = 0,
		.pos_regid = GPU_REG_NONE, .ij_regid = GPU_REG_NONE, .color_regid = GPU_REG(0, 0),
	},
	[GPU_SHADER_C_VS] = {
		.code = a5xx_shader_c_vs, .ndwords = ARRAY_SIZE(a5xx_shader_c_vs),
		.instrlen = 1, .constlen = 0, .max_reg = 1, .max_half_reg = -1,
		.nattr = 2, .attr = { { GPU_REG(1, 0), 0xf }, { GPU_REG(0, 0), 0xf } },
		.nvar = 1, .var = { { .regid = GPU_REG(0, 0) } },
		.pos_regid = GPU_REG(1, 0), .ij_regid = GPU_REG_NONE, .color_regid = GPU_REG_NONE,
	},
	[GPU_SHADER_C_FS] = {
		.code = a5xx_shader_c_fs, .ndwords = ARRAY_SIZE(a5xx_shader_c_fs),
		.instrlen = 1, .constlen = 0, .max_reg = 1, .max_half_reg = -1,
		.total_in = 4,
		.nvar = 1, .var = { { .compmask = 0xf, .inloc = 0 } },
		.pos_regid = GPU_REG_NONE, .ij_regid = GPU_REG(0, 0), .color_regid = GPU_REG(0, 2),
	},
	[GPU_SHADER_D_VS] = {
		.code = a5xx_shader_d_vs, .ndwords = ARRAY_SIZE(a5xx_shader_d_vs),
		.instrlen = 1, .constlen = 0, .max_reg = 1, .max_half_reg = -1,
		.nattr = 2, .attr = { { GPU_REG(0, 2), 0xf }, { GPU_REG(0, 0), 0x3 } },
		.nvar = 1, .var = { { .regid = GPU_REG(0, 0) } },
		.pos_regid = GPU_REG(0, 2), .ij_regid = GPU_REG_NONE, .color_regid = GPU_REG_NONE,
	},
	[GPU_SHADER_D_FS] = {
		.code = a5xx_shader_d_fs, .ndwords = ARRAY_SIZE(a5xx_shader_d_fs),
		.instrlen = 1, .constlen = 0, .max_reg = 1, .max_half_reg = -1,
		.total_in = 2,
		.nvar = 1, .var = { { .compmask = 0x3, .inloc = 0 } },
		.pos_regid = GPU_REG_NONE, .ij_regid = GPU_REG(0, 0), .color_regid = GPU_REG(1, 0),
		.pixlod = true,
	},
	[GPU_SHADER_E_FS] = {
		.code = a5xx_shader_e_fs, .ndwords = ARRAY_SIZE(a5xx_shader_e_fs),
		.instrlen = 1, .constlen = 4, .max_reg = 2, .max_half_reg = -1,
		.total_in = 2,
		.nvar = 1, .var = { { .compmask = 0x3, .inloc = 0 } },
		.pos_regid = GPU_REG_NONE, .ij_regid = GPU_REG(0, 0), .color_regid = GPU_REG(2, 0),
		.pixlod = true,
	},
	[GPU_SHADER_F_VS] = {
		.code = a5xx_shader_f_vs, .ndwords = ARRAY_SIZE(a5xx_shader_f_vs),
		.instrlen = 1, .constlen = 0, .max_reg = 2, .max_half_reg = -1,
		.nattr = 3, .attr = { { GPU_REG(1, 2), 0xf }, { GPU_REG(1, 0), 0x3 }, { GPU_REG(0, 0), 0xf } },
		.nvar = 2, .var = { { .regid = GPU_REG(0, 0) }, { .regid = GPU_REG(1, 0) } },
		.pos_regid = GPU_REG(1, 2), .ij_regid = GPU_REG_NONE, .color_regid = GPU_REG_NONE,
	},
	[GPU_SHADER_F_FS] = {
		.code = a5xx_shader_f_fs, .ndwords = ARRAY_SIZE(a5xx_shader_f_fs),
		.instrlen = 1, .constlen = 0, .max_reg = 2, .max_half_reg = -1,
		.total_in = 6,
		.nvar = 2, .var = { { .compmask = 0xf, .inloc = 0 }, { .compmask = 0x3, .inloc = 4 } },
		.pos_regid = GPU_REG_NONE, .ij_regid = GPU_REG(0, 0), .color_regid = GPU_REG(0, 0),
		.pixlod = true,
	},
	[GPU_SHADER_G_VS] = {
		.code = a5xx_shader_g_vs, .ndwords = ARRAY_SIZE(a5xx_shader_g_vs),
		.instrlen = 1, .constlen = 4, .max_reg = 3, .max_half_reg = -1,
		.nattr = 3, .attr = { { GPU_REG(2, 0), 0xf }, { GPU_REG(1, 0), 0x3 }, { GPU_REG(0, 0), 0xf } },
		.nvar = 2, .var = { { .regid = GPU_REG(0, 0) }, { .regid = GPU_REG(1, 0) } },
		.pos_regid = GPU_REG(2, 0), .ij_regid = GPU_REG_NONE, .color_regid = GPU_REG_NONE,
	},
	[GPU_SHADER_G_FS] = {
		.code = a5xx_shader_g_fs, .ndwords = ARRAY_SIZE(a5xx_shader_g_fs),
		.instrlen = 2, .constlen = 4, .max_reg = 2, .max_half_reg = -1,
		.total_in = 8,
		.nvar = 2, .var = { { .compmask = 0xf, .inloc = 0 }, { .compmask = 0xf, .inloc = 4 } },
		.pos_regid = GPU_REG_NONE, .ij_regid = GPU_REG(0, 0), .color_regid = GPU_REG(1, 0),
		.pixlod = true,
	},
};
/* clang-format on */
#endif
