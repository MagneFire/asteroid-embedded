#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "gpu/a5xx.c"

#define GPU_SPACE  0x40000u
#define SMMU_SPACE 0x10000u
#define PHYS       0x80000000u
#define GPU_PHYS   (PHYS + GPU_MEM_BASE)
#define BANK       2
#define TRACE      4096
#define FILE_WORDS 64

static uint32_t memory[A5XX_MEMORY_SIZE / 4];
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
static uint32_t clock_us, read_ptr;
static uint32_t microcode[FILE_WORDS];
static bool irq_attached;
static unsigned unmasked;
static char logged[16384];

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
	} else {
		CHECK(opcode == CP_WAIT_MEM_WRITES && !count);
	}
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
	unmasked = 0;
	secured = cp_runs = false;
	trusted = true;
	trace_count = me_inits = mem_writes = resets = secure_calls = 0;
	read_ptr = 0;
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

int main(void)
{
	chip = &chip_429;
	test_packets();
	test_streams();
	test_start();
	test_streams_of_smmu();
	test_refusals();
	test_timeouts();
	CHECK(!bad_accesses && !unmasked);
	printf("a5xx_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
