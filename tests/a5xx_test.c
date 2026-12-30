#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "gpu/a5xx.c"
#include "gpu/a5xx_shaders.h"
#include "a5xx_pictures.h"

#define GPU_SPACE  0x40000u
#define SMMU_SPACE 0x10000u
#define PHYS       0x80000000u
#define GPU_PHYS   (PHYS + GPU_MEM_BASE)
#define BANK       2
#define TRACE      4096
#define FILE_WORDS 64

static uint32_t memory[(A5XX_MEMORY_SIZE + A5XX_PICTURES_SIZE) / 4];
uint8_t *a5xx_host_memory = (uint8_t *)memory;
uint32_t phys_offset = PHYS;

static uint32_t gpu_regs[GPU_SPACE / 4], smmu_regs[SMMU_SPACE / 4], gcc_regs[0x60000 / 4];

static struct {
	uint32_t reg, value;
} trace[TRACE];

static struct {
	bool gx_sticks, clock_sticks, bypass_refused, bus_sticks, reset_frees_bus;
	bool no_memory_write, no_microcode;
	uint32_t stops_at;
	int secure_result;
} fault;

static bool secured, trusted, cp_runs;
static unsigned trace_count, bad_accesses, me_inits, mem_writes, resets, secure_calls;
static uint32_t clock_us, read_ptr, last_opcode;
static uint32_t microcode[FILE_WORDS];
static uint32_t render_mode;
static bool irq_attached;
static unsigned interrupts, unmasked;
static void (*irq_handler)(void);
static char logged[16384];

#define BLOCKS 16

static uint32_t loaded_code[BLOCKS], texture[12], sampler[4];
static float loaded_consts[BLOCKS][32];
static unsigned draws;

static uint32_t *physical(uint32_t low, uint32_t high);

static float as_float(uint32_t bits)
{
	float value;
	memcpy(&value, &bits, sizeof value);
	return value;
}

static void load_state(const uint32_t *arg, uint32_t count)
{
	uint32_t block = arg[0] >> 18 & 0xf, source = arg[0] >> 16 & 3, units = arg[0] >> 22;
	uint32_t type = arg[1] & 3, first = arg[0] & 0x3fff;
	CHECK(first == 0 && units && arg[2] == 0);
	if (source == 2) {
		CHECK(count == 3 && type == 0 && (block == 8 || block == 12));
		loaded_code[block] = arg[1];
	} else if (block == 4) {
		CHECK(source == 0 && units == 1 && count == (type ? 15u : 7u));
		if (count == (type ? 15u : 7u))
			memcpy(type ? texture : sampler, arg + 3, (count - 3) * 4);
	} else {
		CHECK((block == 8 || block == 12) && source == 0 && type == 1);
		CHECK(count == 3 + units * 4 && units % 4 == 0 && units <= 8);
		memcpy(loaded_consts[block], arg + 3, (count - 3) * 4);
	}
}

static enum gpu_shader_id shader_at(uint32_t address, uint32_t block)
{
	uint32_t offset = address - GPU_PHYS - SHADERS_AT, shader_id = offset / SHADER_SPACING;
	CHECK(offset % SHADER_SPACING == 0 && shader_id < GPU_SHADERS);
	CHECK(loaded_code[block] == address);
	shader_id %= GPU_SHADERS;
	const struct gpu_shader *shader = &a5xx_shaders[shader_id];
	const uint32_t *code = physical(address, 0);
	CHECK(!memcmp(code, shader->code, shader->ndwords * 4));
	for (uint32_t i = shader->ndwords; i < shader->instrlen * 32u; i++)
		CHECK(code[i] == 0);
	return (enum gpu_shader_id)shader_id;
}

static void run_vertex(enum gpu_shader_id shader_id, uint32_t index, float *vpc)
{
	float regs[64] = { 0 };
	const float *consts = loaded_consts[8];
	for (uint32_t i = 0; i < gpu_regs[0xe400]; i++) {
		const uint32_t *fetch = &gpu_regs[0xe40a + i * 4];
		uint32_t decode = gpu_regs[0xe48a + i * 2], dest = gpu_regs[0xe4ca + i];
		uint32_t format = decode >> 20 & 0xff;
		CHECK((decode & 0x1f) == i && decode >> 30 == 3 && gpu_regs[0xe48b + i * 2] == 1);
		CHECK((format == 130 && (dest & 0xf) == 0xf) ||
		      (format == 103 && (dest & 0xf) == 3));
		CHECK(index * fetch[3] + (format == 130 ? 16 : 8) <= fetch[2]);
		const uint32_t *words = physical(fetch[0] + index * fetch[3], fetch[1]);
		for (unsigned component = 0; component < 4; component++)
			if (dest >> component & 1)
				regs[(dest >> 4) + component] = as_float(words[component]);
	}
	if (shader_id == GPU_SHADER_G_VS) {
		regs[6] = regs[8] * consts[0] + consts[2] - consts[4];
		regs[7] = regs[9] * consts[1] + consts[3] - consts[5];
	}
	uint32_t outputs = gpu_regs[0xe592];
	for (uint32_t i = 0; i < outputs; i++) {
		uint32_t out = gpu_regs[0xe593 + i / 2] >> (i % 2 * 16) & 0xffff;
		uint32_t place = gpu_regs[0xe5a3 + i / 4] >> (i % 4 * 8) & 0xff;
		CHECK(i + 1 < outputs || (out >> 8) == 0xf);
		CHECK(i + 1 < outputs || place + 4 == (gpu_regs[0xe280] & 0x7f));
		for (unsigned component = 0; component < 4; component++)
			if (out >> (8 + component) & 1)
				vpc[place + component] = regs[(out & 0xff) + component];
	}
}

static float texel_channel(int x, int y, unsigned channel)
{
	int width = texture[1] & 0x7fff, height = texture[1] >> 15 & 0x7fff;
	uint32_t format = texture[0] >> 22 & 0xff, pitch = texture[2] >> 7 & 0x3fffff;
	uint32_t swizzle = texture[0] >> (4 + channel * 3) & 7;
	x = x < 0 ? 0 : x >= width ? width - 1 : x;
	y = y < 0 ? 0 : y >= height ? height - 1 : y;
	CHECK(texture[2] >> 29 == 1 && (texture[0] & 0xf) == 0 && texture[5] >> 17 == 1);
	const uint8_t *row =
		(const uint8_t *)physical(texture[4], texture[5] & 0x1ffff) + (uint32_t)y * pitch;
	CHECK(format == 48 || (format == 3 && swizzle == 0));
	return (format == 3 ? row[x] : row[x * 4 + (int)swizzle]) / 255.0f;
}

static void sample(float across, float down, float *color)
{
	int width = texture[1] & 0x7fff, height = texture[1] >> 15 & 0x7fff;
	bool linear = sampler[0] >> 1 & 3;
	float x = across * (float)width - (linear ? 0.5f : 0),
	      y = down * (float)height - (linear ? 0.5f : 0);
	int left = (int)(x + 8) - 8, top = (int)(y + 8) - 8;
	float right = linear ? x - (float)left : 0, below = linear ? y - (float)top : 0;
	CHECK(gpu_regs[0xe750] == 1 && (sampler[0] >> 1 & 3) == (sampler[0] >> 3 & 3));
	for (unsigned i = 0; i < 4; i++)
		color[i] = (texel_channel(left, top, i) * (1 - right) +
			    texel_channel(left + 1, top, i) * right) *
				   (1 - below) +
			   (texel_channel(left, top + 1, i) * (1 - right) +
			    texel_channel(left + 1, top + 1, i) * right) *
				   below;
}

static float positive(float value)
{
	return value > 0 ? value : 0;
}

static void run_fragment(enum gpu_shader_id shader_id, const float *vpc, float *color)
{
	const float *consts = loaded_consts[12];
	bool tinted = shader_id == GPU_SHADER_F_FS || shader_id == GPU_SHADER_G_FS;
	if (shader_id == GPU_SHADER_B_FS || shader_id == GPU_SHADER_C_FS) {
		memcpy(color, shader_id == GPU_SHADER_B_FS ? consts : vpc, 4 * sizeof *color);
		return;
	}
	sample(vpc[tinted ? 4 : 0], vpc[tinted ? 5 : 1], color);
	float cover = 1;
	if (shader_id == GPU_SHADER_G_FS) {
		float across = positive(fabsf(vpc[6]) - consts[2]),
		      down = positive(fabsf(vpc[7]) - consts[3]);
		cover = positive(consts[4] - sqrtf(across * across + down * down) + 0.5f);
		cover = cover > 1 ? 1 : cover;
	}
	for (unsigned i = 0; i < 4; i++)
		color[i] *= (tinted                       ? vpc[i] :
			     shader_id == GPU_SHADER_E_FS ? consts[i] :
							    1) *
			    cover;
}

static void write_pixel(int x, int y, const float *color)
{
	uint32_t info = gpu_regs[0xe152], control = gpu_regs[0xe150];
	uint32_t *pixel = physical(gpu_regs[0xe155], gpu_regs[0xe156]) +
			  (uint32_t)y * gpu_regs[0xe153] * 16 + (uint32_t)x;
	bool blends = control & 3;
	uint32_t before = *pixel, after = 0;
	CHECK(info == 0x30 || info == (0x30 | 1 << 13));
	CHECK(control == (blends ? 0x7e3 : 0x7e0));
	CHECK((gpu_regs[0xe5c9] & 0xff) == blends && gpu_regs[0xe1a9] == (0xffff0000u | blends));
	CHECK(gpu_regs[0xe151] == (blends ? 0x07010701 : 0x00010001));
	for (unsigned i = 0; i < 4; i++) {
		unsigned byte = info >> 13 && i < 3 ? 2 - i : i;
		float value = color[i];
		if (blends)
			value += (float)(before >> (byte * 8) & 0xff) / 255 * (1 - color[3]);
		value = value < 0 ? 0 : value > 1 ? 1 : value;
		after |= (uint32_t)(value * 255 + 0.5f) << (byte * 8);
	}
	*pixel = after;
}

/* On an edge, a pixel is only in the triangle left or top of it. */
static bool is_covered(int64_t area, int step_x, int step_y)
{
	return area > 0 || (area == 0 && (step_y < 0 || (step_y == 0 && step_x > 0)));
}

/* The corners snap to 1/256 pixel. */
static void run_triangle(enum gpu_shader_id vertex, enum gpu_shader_id fragment, uint32_t first)
{
	float vpc[3][32] = { 0 };
	int corners[3][2];
	const uint32_t *viewport = &gpu_regs[0xe010];
	uint32_t place = (gpu_regs[0xe280] & 0x7f) - 4, last = gpu_regs[0xe0eb];
	for (unsigned i = 0; i < 3; i++) {
		run_vertex(vertex, first + i, vpc[i]);
		CHECK(vpc[i][place + 2] == 0 && vpc[i][place + 3] == 1);
		for (unsigned axis = 0; axis < 2; axis++)
			corners[i][axis] = (int)lroundf(
				256 * (as_float(viewport[axis * 2]) +
				       as_float(viewport[axis * 2 + 1]) * vpc[i][place + axis]));
	}
	int64_t whole = (int64_t)(corners[1][0] - corners[0][0]) * (corners[2][1] - corners[0][1]) -
			(int64_t)(corners[1][1] - corners[0][1]) * (corners[2][0] - corners[0][0]);
	CHECK(whole > 0);
	for (int y = 0; y <= (int)(last >> 16); y++)
		for (int x = 0; x <= (int)(last & 0xffff); x++) {
			float weights[3], inputs[32] = { 0 }, color[4];
			bool covered = true;
			for (unsigned i = 0; i < 3; i++) {
				const int *from = corners[(i + 1) % 3],
					  *next = corners[(i + 2) % 3];
				int step_x = next[0] - from[0], step_y = next[1] - from[1];
				int64_t area = (int64_t)step_x * (y * 256 + 128 - from[1]) -
					       (int64_t)step_y * (x * 256 + 128 - from[0]);
				covered &= is_covered(area, step_x, step_y);
				weights[i] = (float)area / (float)whole;
			}
			if (!covered)
				continue;
			for (unsigned i = 0; i < place; i++)
				inputs[i] = weights[0] * vpc[0][i] + weights[1] * vpc[1][i] +
					    weights[2] * vpc[2][i];
			run_fragment(fragment, inputs, color);
			write_pixel(x, y, color);
		}
}

static void check_draw_state(const struct gpu_shader *vertex, const struct gpu_shader *fragment)
{
	uint32_t vs_consts = vertex->constlen / 4, stride = fragment->total_in + 4u;
	uint32_t fs_config = 1 | vs_consts << 1 | (64u - fragment->instrlen) << 8;
	uint32_t last = gpu_regs[0xe0eb];
	CHECK(gpu_regs[0xe140] == 1u << 17 && gpu_regs[0x0cc7] == 0x10000000);
	CHECK(gpu_regs[0xe0ab] == last && gpu_regs[0xe0cb] == last && gpu_regs[0xe212] == last);
	CHECK(gpu_regs[0xe78b] == 1 && gpu_regs[0xe584] == 1);
	CHECK(gpu_regs[0xe78c] == fs_config && gpu_regs[0xe585] == fs_config);
	CHECK(gpu_regs[0xe791] == vertex->instrlen * 2u &&
	      gpu_regs[0xe792] == fragment->instrlen * 2u);
	CHECK(gpu_regs[0xe7c3] == vs_consts && gpu_regs[0xe7c4] == vertex->instrlen);
	CHECK(gpu_regs[0xe7d7] == fragment->constlen / 4u &&
	      gpu_regs[0xe7d8] == fragment->instrlen);
	CHECK(gpu_regs[0xe590] == (6u | (uint32_t)(vertex->max_reg + 1) << 10));
	CHECK(gpu_regs[0xe5c0] ==
	      (0x4000eu | (uint32_t)(fragment->max_reg + 1) << 10 |
	       (fragment->total_in ? 1u << 16 : 0) | (fragment->pixlod ? 1u << 20 : 0)));
	CHECK(gpu_regs[0xe384] == (stride | 0x400));
	CHECK(gpu_regs[0xe280] == (stride | 0x10000 | (fragment->total_in ? 0x800 : 0)));
	CHECK(gpu_regs[0xe29d] == (fragment->total_in | 0xff00u));
	CHECK(gpu_regs[0xe294] == ~((1u << fragment->total_in) - 1) && gpu_regs[0xe295] == ~0u);
	CHECK((gpu_regs[0xe787] & 0xff) == fragment->ij_regid && gpu_regs[0xe788] == 0xfcfcfcfc);
	CHECK(gpu_regs[0xe005] == (fragment->total_in ? 1 : 0));
	CHECK(gpu_regs[0xe5cb] == fragment->color_regid && gpu_regs[0xe5d3] == 0x30);
	CHECK(gpu_regs[0xe146] == 1 && gpu_regs[0xe5ca] == 0x1f9f81);
	CHECK(gpu_regs[0xe147] == 0xf && gpu_regs[0xe141] == 8 && gpu_regs[0xe0a0] == 8);
	CHECK(gpu_regs[0xe3b0] == 0 && gpu_regs[0xe4f0] == 0);
	CHECK(gpu_regs[0x0cc4] == 0x100200 && gpu_regs[0x0e60] == 0x800400);
}

static void run_draw(const uint32_t *arg, uint32_t count)
{
	CHECK(count == 3 && arg[0] == 0x884 && arg[1] == 1 && arg[2] && arg[2] % 3 == 0);
	enum gpu_shader_id vertex = shader_at(gpu_regs[0xe5ac], 8),
			   fragment = shader_at(gpu_regs[0xe5c3], 12);
	CHECK(gpu_regs[0xe5ad] == 0 && gpu_regs[0xe5c4] == 0);
	check_draw_state(&a5xx_shaders[vertex], &a5xx_shaders[fragment]);
	for (uint32_t first = 0; first < arg[2]; first += 3)
		run_triangle(vertex, fragment, first);
	draws++;
}

static bool is_branch(uint32_t offset)
{
	return offset == 0x59020 || offset == 0x59028 || offset == 0x59030 || offset == 0x59034 ||
	       offset == 0x59040 || offset == 0x5904c;
}

static bool domain_is_on(uint32_t offset)
{
	return !(gcc_regs[offset / 4] & 1) && !(offset == 0x5901c && fault.gx_sticks);
}

static bool branch_is_on(uint32_t offset)
{
	return (gcc_regs[offset / 4] & 1) && !(offset == 0x59020 && fault.clock_sticks);
}

static bool smmu_is_reachable(void)
{
	return secured && domain_is_on(0x59044) && branch_is_on(0x59028) && branch_is_on(0x59034);
}

static bool gpu_is_reachable(void)
{
	return smmu_is_reachable() && domain_is_on(0x5901c) && branch_is_on(0x59020) &&
	       branch_is_on(0x59030) && branch_is_on(0x5904c) && branch_is_on(0x59040);
}

static bool in_range(uint32_t address, uint32_t base, uint32_t size)
{
	return address >= base && address < base + size;
}

static void bad_access(uint32_t address)
{
	printf("access to %08x hangs\n", (unsigned)address);
	bad_accesses++;
}

static uint32_t *physical(uint32_t low, uint32_t high)
{
	CHECK(high == 0);
	if (!in_range(low, GPU_PHYS, sizeof memory)) {
		CHECKF(false, "GPU address %08x", (unsigned)low);
		return memory;
	}
	return &memory[(low - GPU_PHYS) / 4];
}

static bool bits_are_odd(uint32_t value)
{
	return __builtin_popcount(value) & 1;
}

static uint32_t next_word(void)
{
	uint32_t word = physical(gpu_regs[CP_RB_BASE], gpu_regs[CP_RB_BASE + 1])[read_ptr];
	read_ptr = (read_ptr + 1) % RING_WORDS;
	return word;
}

static void run_opcode(uint32_t opcode, const uint32_t *arg, uint32_t count)
{
	static const uint32_t me_init[8] = { 0x2f, 3, 0x20000000, 0, 0, 0xb, 0, 0 };
	if (opcode == CP_ME_INIT) {
		CHECK(count == 8 && !memcmp(arg, me_init, sizeof me_init));
		me_inits++;
	} else if (opcode == CP_MEM_WRITE) {
		CHECK(count == 3 && me_inits && !trusted);
		mem_writes++;
		if (!fault.no_memory_write)
			*physical(arg[0], arg[1]) = arg[2];
	} else if (opcode == 0x46 && count == 4) {
		/* The colors reach memory before the fence does. */
		static bool flushed;
		CHECK(arg[0] == 29 || (arg[0] == (4 | 1u << 31) && flushed));
		CHECK(arg[0] == 29 || last_opcode == 0x26);
		flushed = arg[0] == 29;
		*physical(arg[1], arg[2]) = arg[3];
		if (arg[0] >> 31 && irq_attached && (gpu_regs[RBBM_INT_0_MASK] & BIT(20))) {
			gpu_regs[RBBM_INT_0_STATUS] = BIT(20);
			interrupts++;
			irq_handler();
		}
	} else if (opcode == 0x30) {
		load_state(arg, count);
	} else if (opcode == 0x38) {
		CHECK(render_mode == 1);
		run_draw(arg, count);
	} else if (opcode == 0x43) {
		CHECK(count == 3 && arg[0] == 1u << 18);
	} else if (opcode == 0x64) {
		CHECK(count == 1 && arg[0] == 1);
	} else if (opcode == 0x6c) {
		CHECK(count == 5 && arg[0] == 1);
		render_mode = arg[0];
	} else {
		CHECK((opcode == 0x46 && count == 1) ||
		      ((opcode == 0x26 || opcode == CP_WAIT_MEM_WRITES) && !count));
	}
	last_opcode = opcode;
}

static void run_ring(void)
{
	while (cp_runs && read_ptr != gpu_regs[CP_RB_WPTR]) {
		uint32_t start = read_ptr, header = next_word(), arg[128];
		if (fault.stops_at && header == fault.stops_at) {
			read_ptr = start;
			cp_runs = false;
			return;
		}
		bool registers = header >> 28 == 4;
		uint32_t count = header & (registers ? 0x7f : 0x3fff);
		uint32_t target = registers ? header >> 8 & 0x3ffff : header >> 16 & 0x7f;
		CHECK(registers || header >> 28 == 7);
		CHECK(bits_are_odd(count) != (header >> (registers ? 7 : 15) & 1));
		CHECK(bits_are_odd(target) != (header >> (registers ? 27 : 23) & 1));
		if (count > ARRAY_SIZE(arg))
			abort();
		for (uint32_t i = 0; i < count; i++)
			arg[i] = next_word();
		if (registers)
			memcpy(&gpu_regs[target], arg, count * 4);
		else
			run_opcode(target, arg, count);
	}
}

static uint32_t gcc_read(uint32_t offset)
{
	uint32_t value = gcc_regs[offset / 4];
	if (is_branch(offset))
		return value | (branch_is_on(offset) ? 0 : BIT(31));
	if (offset == 0x5901c || offset == 0x59044)
		return value | (domain_is_on(offset) ? BIT(31) : 0);
	if (offset == 0x59000)
		return (value & ~BIT(0)) | (value & BIT(1) ? 0 : BIT(31));
	return offset == chip->gpll0_status ? chip->gpll0_ready : value;
}

static uint32_t gpu_reg_read(uint32_t reg)
{
	if (reg == VBIF_VERSION)
		return 0x20040000;
	if (reg == CP_RB_RPTR) {
		run_ring();
		return read_ptr;
	}
	if (reg == RBBM_STATUS)
		return RBBM_STATUS_HI_BUSY | (read_ptr == gpu_regs[CP_RB_WPTR] ? 0 : BIT(31));
	if (reg == VBIF_XIN_HALT_CTRL1)
		return fault.bus_sticks ? 0 : gpu_regs[VBIF_XIN_HALT_CTRL0];
	return gpu_regs[reg];
}

uint32_t readl(uint32_t address)
{
	if (in_range(address, GPU_REGS, GPU_SPACE)) {
		if (!gpu_is_reachable())
			bad_access(address);
		return gpu_reg_read((address - GPU_REGS) / 4);
	}
	if (in_range(address, SMMU_REGS, SMMU_SPACE)) {
		if (!smmu_is_reachable())
			bad_access(address);
		uint32_t offset = address - SMMU_REGS, value = smmu_regs[offset / 4];
		return offset == 0x6000 && (value & BIT(2)) ? value | BIT(3) : value;
	}
	if (!in_range(address, chip->gcc, sizeof gcc_regs))
		abort();
	return gcc_read(address - chip->gcc);
}

static void gpu_reg_write(uint32_t reg, uint32_t value)
{
	if (trace_count == TRACE)
		abort();
	trace[trace_count].reg = reg;
	trace[trace_count++].value = value;
	gpu_regs[reg] = value;
	if (reg == CP_RB_WPTR) {
		run_ring();
	} else if (reg == RBBM_INT_CLEAR_CMD) {
		gpu_regs[RBBM_INT_0_STATUS] &= ~value;
	} else if (reg == CP_ME_CNTL && !value) {
		/* Bypassed, or the microcode would not be found. */
		CHECK(!(smmu_regs[(SMMU_BANK(BANK) + BANK_SCTLR) / 4] & 1) ||
		      (smmu_regs[0] & CR0_CLIENTPD));
		cp_runs = true;
		read_ptr = 0;
	} else if (reg == RBBM_SECVID_TRUST_CNTL) {
		trusted = value;
	} else if (reg == RBBM_SW_RESET_CMD && value) {
		resets++;
		if (fault.reset_frees_bus)
			fault.bus_sticks = false;
	}
}

void writel(uint32_t value, uint32_t address)
{
	if (in_range(address, GPU_REGS, GPU_SPACE)) {
		if (!gpu_is_reachable())
			bad_access(address);
		gpu_reg_write((address - GPU_REGS) / 4, value);
	} else if (in_range(address, SMMU_REGS, SMMU_SPACE)) {
		uint32_t offset = address - SMMU_REGS;
		if (!smmu_is_reachable())
			bad_access(address);
		if (offset == SMMU_BANK(BANK) + BANK_SCTLR && fault.bypass_refused)
			return;
		if (offset == SMMU_BANK(BANK) + BANK_FSR)
			value = smmu_regs[offset / 4] & ~value;
		smmu_regs[offset / 4] = value;
	} else {
		if (!in_range(address, chip->gcc, sizeof gcc_regs))
			abort();
		uint32_t offset = address - chip->gcc;
		/* The status bit is not the software's. */
		gcc_regs[offset / 4] = value & ~BIT(31);
		if (offset == 0x59044 && (value & 1))
			secured = false;
		/* The handler would read registers that are off. */
		unmasked += irq_attached && !gpu_is_reachable();
	}
}

uint32_t time_us(void)
{
	return ++clock_us;
}

void delay_us(uint32_t duration_us)
{
	clock_us += duration_us;
}

/* NOLINTNEXTLINE(readability-identifier-length) */
void irq_attach(unsigned id, void (*fn)(void))
{
	CHECK(id == 65 && gpu_is_reachable());
	irq_attached = true;
	irq_handler = fn;
}

/* NOLINTNEXTLINE(readability-identifier-length) */
void irq_mask(unsigned id)
{
	CHECK(id == 65);
	irq_attached = false;
}

void irq_disable(void)
{
}

void irq_enable(void)
{
}

int scm_restore_sec_cfg(uint32_t device, uint32_t bank)
{
	CHECK(device == 18 && bank == 0);
	CHECK(domain_is_on(0x59044) && branch_is_on(0x59028) && branch_is_on(0x59034));
	secure_calls++;
	secured = !fault.secure_result;
	return fault.secure_result;
}

const void *firmware_get(const char *name, uint32_t *size)
{
	if (fault.no_microcode)
		return NULL;
	CHECK(!strcmp(name, "a530_pm4.fw") || !strcmp(name, "a530_pfp.fw"));
	*size = strstr(name, "pm4") ? sizeof microcode : sizeof microcode - 16;
	return microcode;
}

void log_printf(const char *fmt, ...)
{
	size_t len = strlen(logged);
	va_list args;
	va_start(args, fmt);
	vsnprintf(logged + len, sizeof logged - len, fmt, args);
	va_end(args);
}

static void reset_fake(void)
{
	memset(gpu_regs, 0, sizeof gpu_regs);
	memset(smmu_regs, 0, sizeof smmu_regs);
	memset(gcc_regs, 0, sizeof gcc_regs);
	memset(memory, 0x55, sizeof memory);
	memset(&fault, 0, sizeof fault);
	gcc_regs[0x5901c / 4] = gcc_regs[0x59044 / 4] = 1;
	/* Stream 0 is in the second of three groups, for bank 2 of 4. */
	smmu_regs[SMMU_ID0 / 4] = ID0_STREAM_MATCH | 3;
	smmu_regs[SMMU_ID1 / 4] = 4;
	smmu_regs[SMMU_SMR(0) / 4] = SMR_VALID | 7;
	smmu_regs[SMMU_S2CR(0) / 4] = 1;
	smmu_regs[SMMU_SMR(1) / 4] = SMR_VALID | 3 << 16;
	smmu_regs[SMMU_S2CR(1) / 4] = BANK;
	smmu_regs[(SMMU_BANK(BANK) + BANK_SCTLR) / 4] = SCTLR_M | SCTLR_CFCFG | 0x20;
	smmu_regs[(SMMU_BANK(BANK) + BANK_FSR) / 4] = 0x40000002;
	for (uint32_t i = 0; i < FILE_WORDS; i++)
		microcode[i] = 0xa0000000u + i;
	microcode[1] = 0x005ff11a;
	microcode[3] = 0x00113001;
	stuck = running = ready = hung = false;
	irq_attached = false;
	interrupts = unmasked = draws = 0;
	secured = cp_runs = false;
	trusted = true;
	trace_count = me_inits = mem_writes = resets = secure_calls = 0;
	read_ptr = last_opcode = 0;
	logged[0] = 0;
}

static bool is_powered_down(void)
{
	return !domain_is_on(0x5901c) && !domain_is_on(0x59044) && !(gcc_regs[0x59000 / 4] & 2) &&
	       !((gcc_regs[0x59020 / 4] | gcc_regs[0x59028 / 4] | gcc_regs[0x59030 / 4] |
		  gcc_regs[0x59034 / 4] | gcc_regs[0x59040 / 4] | gcc_regs[0x5904c / 4]) &
		 1);
}

static uint32_t written(uint32_t reg)
{
	for (unsigned i = trace_count; i-- > 0;)
		if (trace[i].reg == reg)
			return trace[i].value;
	CHECKF(false, "register %04x never written", (unsigned)reg);
	return 0;
}

static unsigned position(uint32_t reg)
{
	for (unsigned i = 0; i < trace_count; i++)
		if (trace[i].reg == reg)
			return i;
	return TRACE;
}

static void test_packets(void)
{
	/* From the vendor's own streams. */
	CHECK(a5xx_packet4(0x0e06, 1) == 0x400e0601);
	CHECK(a5xx_packet4(0xe78a, 1) == 0x40e78a01);
	CHECK(a5xx_packet4(0xe784, 1) == 0x48e78401);
	CHECK(a5xx_packet4(0xe78b, 5) == 0x48e78b85);
	CHECK(a5xx_packet7(0x30, 0x43) == 0x70b00043);
	CHECK(a5xx_packet7(CP_ME_INIT, 8) == 0x70c80008);
	CHECK(a5xx_packet7(CP_MEM_WRITE, 3) == 0x703d8003);
	CHECK(a5xx_packet7(0x26, 0) == 0x70268000);
	for (uint32_t i = 0; i < 0x40000; i++)
		if (odd_parity(i) == bits_are_odd(i)) {
			CHECKF(false, "parity of %05x", (unsigned)i);
			break;
		}
}

static void test_streams(void)
{
	static const uint32_t mem_write[] = {
		0x703d8003, GPU_PHYS + SCRATCH_VALUE, 0, 0x12345678, 0x70928000,
	};
	reset_fake();
	write_ptr = 0;
	emit_mem_write(SCRATCH_VALUE, 0x12345678);
	CHECK(write_ptr == ARRAY_SIZE(mem_write) && !memcmp(memory, mem_write, sizeof mem_write));
	write_ptr = RING_WORDS - 1;
	emit_me_init();
	CHECK(write_ptr == 8);
	CHECK(memory[RING_WORDS - 1] == 0x70c80008 && memory[0] == 0x2f && memory[5] == 0xb);
}

static void test_start(void)
{
	reset_fake();
	CHECK(!a5xx_is_ready() && a5xx_resume() && a5xx_is_ready());
	CHECK(secure_calls == 1 && me_inits == 1 && mem_writes == 1 && !resets && !logged[0]);
	CHECK(gpu_is_reachable() && irq_attached && written(0x38) == BIT(20));
	CHECK(gcc_regs[0x45000 / 4] == 1 && (gcc_regs[0x5901c / 4] >> 12 & 0xf) == 5);
	CHECK(memory[SCRATCH_VALUE / 4] == VALUE_WRITTEN);
	CHECK(smmu_regs[(SMMU_BANK(BANK) + BANK_SCTLR) / 4] == (SCTLR_HUPCF | 0x20));
	CHECK(smmu_regs[(SMMU_BANK(BANK) + BANK_FSR) / 4] == 0);
	CHECK(smmu_regs[SMMU_MICRO_CTRL / 4] == 0x270 && smmu_regs[0x6b68 / 4] == 0x0aaab92a);

	CHECK(!memcmp(&memory[PM4_AT / 4], &microcode[1], sizeof microcode - 4));
	CHECK(!memcmp(&memory[PFP_AT / 4], &microcode[1], sizeof microcode - 20));
	CHECK(memory[PFP_AT / 4 + FILE_WORDS - 5] == 0x55555555);
	CHECK(written(0x838) == GPU_PHYS + PM4_AT && written(0x839) == 0);
	CHECK(written(0x835) == GPU_PHYS + PFP_AT && written(0x836) == 0);
	CHECK(written(0x800) == GPU_PHYS && written(0x801) == 0);
	CHECK(written(0x804) == GPU_PHYS + SCRATCH_READ_PTR && written(0x805) == 0);
	CHECK(written(0x802) == 0x0800020c);
	CHECK(position(0x838) < position(0x832) && position(0x835) < position(0x832));
	CHECK(position(0x832) < position(0x807) && position(0x807) < position(0xf400));

	CHECK(written(0x825) == 0x20 && written(0x826) == 0x400);
	CHECK(written(0x820) == 0x40000030 && written(0x81f) == 0x20100d0a);
	CHECK(written(0xd00) == 0x40080100);
	CHECK(written(0xcc4) == 1u << 9 && written(0xe60) == (1u << 23 | 1u << 10));
	CHECK(written(0xcc6) == 1u << 1 && written(0xf02) == 1u << 7);
	CHECK(written(0xe8b) == 0x100000 && written(0xe8d) == 0x121fff);

	CHECK(a5xx_resume() && secure_calls == 1);
	a5xx_suspend();
	CHECK(!a5xx_is_ready() && !irq_attached && is_powered_down());

	uint32_t start_t = clock_us;
	CHECK(!a5xx_fence_wait(1) && clock_us - start_t < 1000);
	CHECK(!bad_accesses && !logged[0]);
}

static void test_streams_of_smmu(void)
{
	uint32_t route = 0;
	int bank;
	reset_fake();
	secured = true;
	gcc_regs[0x59044 / 4] = 0;
	gcc_regs[0x59028 / 4] = gcc_regs[0x59034 / 4] = 1;
	CHECK(smmu_find_stream(0, &route) && route == BANK);
	CHECK(smmu_find_stream(2, &route) && route == BANK);
	CHECK(smmu_find_stream(7, &route) && route == 1);
	CHECK(!smmu_find_stream(8, &route));
	CHECK(smmu_find_bank(&bank) == 0 && bank == BANK);

	smmu_regs[SMMU_S2CR(1) / 4] = 1 << 16;
	CHECK(smmu_find_bank(&bank) == 0 && bank == -1);
	smmu_regs[SMMU_S2CR(1) / 4] = 2 << 16;
	CHECK(smmu_find_bank(&bank) == -EIO && bank == -1);
	smmu_regs[SMMU_S2CR(1) / 4] = 4;
	CHECK(smmu_find_bank(&bank) == -EIO && bank == -1);
	smmu_regs[SMMU_SMR(1) / 4] = 0;
	CHECK(smmu_find_bank(&bank) == 0 && bank == -1);
	smmu_regs[SMMU_CR0 / 4] = CR0_USFCFG;
	CHECK(smmu_find_bank(&bank) == -EIO);
	smmu_regs[SMMU_CR0 / 4] = CR0_USFCFG | CR0_CLIENTPD;
	CHECK(smmu_find_bank(&bank) == 0 && bank == -1);
	smmu_regs[SMMU_CR0 / 4] = 0;
	smmu_regs[SMMU_ID0 / 4] = 0;
	smmu_regs[SMMU_S2CR(0) / 4] = 3;
	CHECK(smmu_find_bank(&bank) == 0 && bank == 3);
}

static bool fails_to_start(void)
{
	return !a5xx_resume() && !a5xx_is_ready() && !irq_attached && is_powered_down();
}

static void test_refusals(void)
{
	reset_fake();
	fault.bypass_refused = true;
	CHECK(fails_to_start() && !trace_count && strstr(logged, "refuses the bypass"));
	reset_fake();
	fault.secure_result = -EIO;
	CHECK(fails_to_start() && !trace_count);
	reset_fake();
	fault.gx_sticks = true;
	CHECK(fails_to_start() && !trace_count);
	CHECK(strstr(logged, "power domain 5901c stays off"));
	reset_fake();
	fault.clock_sticks = true;
	CHECK(fails_to_start() && !trace_count);
	CHECK(strstr(logged, "clock 59020 stays off"));
	reset_fake();
	fault.no_microcode = true;
	CHECK(fails_to_start() && !trace_count);
	CHECK(strstr(logged, "a530_pm4.fw: not found"));
}

static void test_timeouts(void)
{
	reset_fake();
	fault.stops_at = 0x70c80008;
	uint32_t start_t = clock_us;
	CHECK(fails_to_start() && clock_us - start_t < 2 * IDLE_WAIT_US);
	CHECK(!mem_writes && !resets && strstr(logged, "CP_ME_INIT: rptr 0 of 9"));

	reset_fake();
	fault.stops_at = 0x703d8003;
	CHECK(fails_to_start() && me_inits == 1 && !mem_writes);
	reset_fake();
	fault.no_memory_write = true;
	CHECK(fails_to_start() && mem_writes == 1);
	CHECK(strstr(logged, "memory reads deadbeef, not c0ffee42"));

	reset_fake();
	CHECK(a5xx_resume());
	fault.bus_sticks = fault.reset_frees_bus = true;
	a5xx_suspend();
	CHECK(resets == 1 && is_powered_down());

	reset_fake();
	CHECK(a5xx_resume());
	fault.bus_sticks = true;
	a5xx_suspend();
	CHECK(resets == 1 && gpu_is_reachable() && !a5xx_is_ready());
	CHECK(!a5xx_resume() && secure_calls == 1);
}

static void test_pictures(void)
{
	reset_fake();
	CHECK(a5xx_resume());
	failures += a5xx_check_pictures();
	CHECK(draws == 9 && interrupts == 8);
	a5xx_suspend();
}

/* The values another driver writes for the same shaders and textures. */
static void test_draw_streams(void)
{
	static const uint32_t program[] = { 0x40e29404, 0xffffffc0, ~0u, ~0u, ~0u };
	static const uint32_t draw[] = { 0x70388003, 0x00000884, 1, 3 };
	static const uint32_t fetch[] = { 0x48e40a04, 0x9e001000, 0, 0x78, 0x28 };
	static const uint32_t decode[] = { 0x40e48c02, 0xc6700001, 1, 0x40e4cb01, 0x00000043 };
	static const uint32_t flush[] = {
		0x70460004, 0x0000001d, GPU_PHYS + SCRATCH_FLUSHED, 0, 1, 0x70268000,
		0x70460004, 0x80000004, GPU_PHYS + SCRATCH_FENCE,   0, 1, 0x70268000,
	};
	reset_fake();
	gcc_regs[0x59044 / 4] = gcc_regs[0x5901c / 4] = 0;
	gcc_regs[0x59020 / 4] = gcc_regs[0x59028 / 4] = gcc_regs[0x59030 / 4] = 1;
	gcc_regs[0x59034 / 4] = gcc_regs[0x59040 / 4] = gcc_regs[0x5904c / 4] = 1;
	secured = true;
	write_ptr = 0;
	a5xx_draw_start();
	a5xx_draw_program(GPU_SHADER_F_VS, GPU_SHADER_F_FS);
	uint32_t length = write_ptr, found = 0;
	for (uint32_t i = 0; i + ARRAY_SIZE(program) <= length; i++)
		found += !memcmp(&memory[i], program, sizeof program);
	CHECK(found == 1);
	write_ptr = 0;
	a5xx_draw_triangles(GPU_MEM_BASE + 0x1000, 40, 3, (const uint8_t[]){ 4, 2, 4 }, 3);
	CHECK(!memcmp(memory, fetch, sizeof fetch));
	CHECK(!memcmp(&memory[15], decode, sizeof decode));
	CHECK(!memcmp(&memory[write_ptr - 4], draw, sizeof draw));
	uint32_t after = write_ptr;
	a5xx_draw_blend(true);
	CHECK(memory[after] == 0x70268000 && memory[after + 1] == 0x48e15002);
	CHECK(memory[after + 2] == 0x7e3 && memory[after + 3] == 0x07010701);
	after = write_ptr;
	a5xx_draw_blend(false);
	CHECK(memory[after] == 0x48e15002 && memory[after + 1] == 0x7e0);
	after = write_ptr;
	a5xx_draw_submit();
	CHECK(write_ptr == after + ARRAY_SIZE(flush));
	CHECK(!memcmp(&memory[after], flush, sizeof flush) && written(0x807) == write_ptr);
	after = write_ptr;
	a5xx_draw_triangles(GPU_MEM_BASE, 16, 1, (const uint8_t[]){ 4 }, 3);
	CHECK(write_ptr == after && strstr(logged, "without a program"));
}

static void draw_frame(void)
{
	const struct gpu_target target = { GPU_MEM_BASE + A5XX_MEMORY_SIZE + 0x4000, 80, 48, 384,
					   false };
	const float color[4] = { 1, 1, 1, 1 };
	a5xx_draw_begin(&target);
	for (unsigned i = 0; i < 4; i++) {
		a5xx_draw_program(GPU_SHADER_A_VS, GPU_SHADER_B_FS);
		a5xx_draw_consts(GPU_STAGE_FS, color, 1);
		a5xx_draw_triangles(GPU_MEM_BASE + A5XX_MEMORY_SIZE, 16, 1, (const uint8_t[]){ 4 },
				    3);
	}
	a5xx_draw_submit();
}

static void test_frames(void)
{
	static const float triangle[] = { -1, 1, 0, 1, 0, 1, 0, 1, -1, 0, 0, 1 };
	reset_fake();
	CHECK(a5xx_resume());

	memcpy(&memory[A5XX_MEMORY_SIZE / 4], triangle, sizeof triangle);
	for (unsigned i = 0; i < 40; i++) {
		draw_frame();
		CHECK(a5xx_draw_wait());
	}
	CHECK(draws == 160 && interrupts == 40 && irq_seen && a5xx_is_ready());

	for (unsigned i = 0; i < 2; i++) {
		a5xx_suspend();
		CHECK(!a5xx_is_ready() && !irq_attached && is_powered_down());
		memset(memory, 0x55, A5XX_MEMORY_SIZE);
		memset(gpu_regs, 0, sizeof gpu_regs);
		trusted = true;
		unsigned starts = secure_calls;
		CHECK(a5xx_resume() && secure_calls == starts + 1 && a5xx_is_ready());
		draw_frame();
		CHECK(a5xx_draw_wait());
	}
	CHECK(!logged[0]);

	fault.stops_at = 0x70388003;
	draw_frame();
	CHECK(!a5xx_draw_wait() && !a5xx_is_ready());
	uint32_t start_t = clock_us;
	for (unsigned i = 0; i < 40; i++)
		draw_frame();
	CHECK(!a5xx_draw_wait() && clock_us - start_t < 1000);
	a5xx_suspend();
	CHECK(is_powered_down() && !unmasked);
	CHECK(!a5xx_draw_wait() && !bad_accesses);
}

int main(void)
{
	chip = &chip_429;
	test_packets();
	test_streams();
	test_start();
	test_streams_of_smmu();
	test_refusals();
	test_timeouts();
	test_pictures();
	test_draw_streams();
	test_frames();
	CHECK(!bad_accesses);
	printf("a5xx_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
