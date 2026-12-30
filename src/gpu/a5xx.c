/* The Adreno 504 of the SDA429W: its power, its SMMU and its command ring. */
#include "asteroid.h"
#include "gpu/a5xx.h"
#include "gpu/a5xx_draw.h"
#include "gpu/a5xx_ring.h"
#include "storage/firmware.h"

#define IRQ_GPU (32 + 33)

#define GPU_REGS  (chip->io_offset + 0x01c00000)
#define SMMU_REGS (chip->io_offset + 0x01c40000)

#define GCC_GPLL_ENA_VOTE GCC(chip->gpll0_vote)
#define GCC_GPLL0_STATUS  GCC(chip->gpll0_status)
#define GCC_GFX3D_CMD     GCC(0x59000)
#define GCC_GFX3D_CFG     GCC(0x59004)
#define GCC_OXILI_GX      GCC(0x5901c)
#define GCC_OXILI_GFX3D   GCC(0x59020)
#define GCC_OXILI_AHB     GCC(0x59028)
#define GCC_BIMC_GPU      GCC(0x59030)
#define GCC_BIMC_GFX      GCC(0x59034)
#define GCC_OXILI_TIMER   GCC(0x59040)
#define GCC_OXILI_CX      GCC(0x59044)
#define GCC_OXILI_AON     GCC(0x5904c)
#define RCG_UPDATE        BIT(0)
#define RCG_ROOT_EN       BIT(1)
#define RCG_ROOT_OFF      BIT(31)
#define GFX3D_XO          0
#define GFX3D_200_MHZ     0x107 /* GPLL0 / 4 */
#define CBCR_ENABLE       BIT(0)
#define CBCR_RETAIN       (BIT(13) | BIT(14))
#define CBCR_OFF          BIT(31)
#define GDSC_COLLAPSE     BIT(0)
#define GDSC_HW_CONTROL   BIT(1)
#define GDSC_SW_OVERRIDE  BIT(2)
#define GDSC_CLK_DIS_MASK (0xfu << 12)
#define GDSC_CLK_DIS_GX   (5u << 12)
#define GDSC_ON           BIT(31)
#define POWER_WAIT_US     1000

#define SMMU_TZ_DEVICE   18
#define SMMU_STREAM      0
#define SMMU_CR0         0x0000
#define SMMU_ID0         0x0020
#define SMMU_ID1         0x0024
#define SMMU_GFSR        0x0048
#define SMMU_SMR(n)      (0x0800 + (n) * 4)
#define SMMU_S2CR(n)     (0x0c00 + (n) * 4)
#define SMMU_CBAR(n)     (0x1000 + (n) * 4)
#define SMMU_MICRO_CTRL  0x6000
#define SMMU_BANK(n)     (0x8000 + (n) * 0x1000)
#define BANK_SCTLR       0x00
#define BANK_FSR         0x58
#define BANK_FAR         0x60
#define BANK_FSYNR0      0x68
#define BANK_FSYNR1      0x6c
#define CR0_CLIENTPD     BIT(0)
#define CR0_USFCFG       BIT(10)
#define ID0_STREAM_MATCH BIT(27)
#define ID0_GROUPS(id0)  ((id0) & 0xff)
#define ID1_BANKS(id1)   ((id1) & 0xff)
#define SMR_VALID        BIT(31)
#define SMR_ID_MASK      0x7fff
#define S2CR_BANK(s2cr)  ((s2cr) & 0xff)
#define S2CR_TYPE(s2cr)  ((s2cr) >> 16 & 3)
#define S2CR_TRANSLATE   0
#define S2CR_BYPASS      1
#define SCTLR_M          BIT(0)
#define SCTLR_CFCFG      BIT(7)
#define SCTLR_HUPCF      BIT(8)
#define MICRO_HALT       BIT(2)
#define MICRO_IDLE       BIT(3)
#define MICRO_WAIT_US    30000

#define RBBM_INTERFACE_HANG_INT_CNTL   0x002f
#define RBBM_INT_CLEAR_CMD             0x0037
#define RBBM_INT_0_MASK                0x0038
#define RBBM_SW_RESET_CMD              0x0043
#define RBBM_AHB_CNTL0                 0x0093
#define RBBM_AHB_CNTL1                 0x0094
#define RBBM_AHB_CNTL2                 0x0095
#define RBBM_PERFCTR_CNTL              0x0464
#define RBBM_PERFCTR_GPU_BUSY_MASKED   0x046f
#define RBBM_INT_0_STATUS              0x04e1
#define RBBM_AHB_ERROR_STATUS          0x04f4
#define RBBM_STATUS                    0x04f5
#define CP_RB_BASE                     0x0800
#define CP_RB_CNTL                     0x0802
#define CP_RB_RPTR_ADDR                0x0804
#define CP_RB_RPTR                     0x0806
#define CP_RB_WPTR                     0x0807
#define CP_ROQ_THRESHOLDS_1            0x081f
#define CP_ROQ_THRESHOLDS_2            0x0820
#define CP_MEQ_THRESHOLDS              0x0825
#define CP_MERCIU_SIZE                 0x0826
#define CP_ME_CNTL                     0x0832
#define CP_CHICKEN_DBG                 0x0833
#define CP_PFP_INSTR_BASE              0x0835
#define CP_PM4_INSTR_BASE              0x0838
#define CP_ADDR_MODE_CNTL              0x0860
#define CP_INTERRUPT_STATUS            0x0b18
#define CP_HW_FAULT                    0x0b1a
#define CP_PROTECT_STATUS              0x0b1c
#define VSC_ADDR_MODE_CNTL             0x0bc1
#define GRAS_ADDR_MODE_CNTL            0x0c81
#define RB_ADDR_MODE_CNTL              0x0cc5
#define PC_DBG_ECO_CNTL                0x0d00
#define PC_ADDR_MODE_CNTL              0x0d01
#define HLSQ_DBG_ECO_CNTL              0x0e04
#define HLSQ_ADDR_MODE_CNTL            0x0e05
#define VFD_ADDR_MODE_CNTL             0x0e41
#define VPC_ADDR_MODE_CNTL             0x0e61
#define UCHE_ADDR_MODE_CNTL            0x0e80
#define UCHE_MODE_CNTL                 0x0e81
#define UCHE_WRITE_THRU_BASE_LO        0x0e87
#define UCHE_WRITE_THRU_BASE_HI        0x0e88
#define UCHE_TRAP_BASE_LO              0x0e89
#define UCHE_TRAP_BASE_HI              0x0e8a
#define UCHE_GMEM_RANGE_MIN_LO         0x0e8b
#define UCHE_GMEM_RANGE_MIN_HI         0x0e8c
#define UCHE_GMEM_RANGE_MAX_LO         0x0e8d
#define UCHE_GMEM_RANGE_MAX_HI         0x0e8e
#define UCHE_CACHE_WAYS                0x0e96
#define SP_ADDR_MODE_CNTL              0x0ec1
#define TPL1_ADDR_MODE_CNTL            0x0f01
#define VBIF_VERSION                   0x3000
#define VBIF_ROUND_ROBIN_QOS_ARB       0x3049
#define VBIF_XIN_HALT_CTRL0            0x3080
#define VBIF_XIN_HALT_CTRL1            0x3081
#define RBBM_SECVID_TRUST_CNTL         0xf400
#define RBBM_SECVID_TSB_ADDR_MODE_CNTL 0xf810

#define RBBM_STATUS_HI_BUSY  BIT(0)
#define RBBM_INT_ERRORS      0x03c002feu
#define RBBM_INT_CACHE_FLUSH BIT(20)
#define VBIF_XIN_ALL         0x7
#define CP_RB_CNTL_NO_UPDATE BIT(27)
#define CP_RB_CNTL_BLOCK_4   (2u << 8)
#define BANK_BIT             1 /* the highest one, 14, less 13 */
#define PC_TWO_PASS_USE_WFI  BIT(8)
#define PFP_TWO_PASS_USE_WFI 0x5ff077 /* the first version with it */
#define HLSQ_LMLOADKILL      BIT(18)
#define GMEM_BASE            0x100000
#define GMEM_SIZE            0x22000

#define CP_WAIT_MEM_WRITES 0x12
#define CP_MEM_WRITE       0x3d
#define CP_ME_INIT         0x48

#define VALUE_UNWRITTEN 0xdeadbeefu
#define VALUE_WRITTEN   0xc0ffee42u
#define IDLE_WAIT_US    200000
#define MEMORY_WAIT_US  10000
#define HALT_WAIT_US    100000
#define SPACE_WAIT_US   1000000
#define FENCE_WAIT_US   100000
#define SUSPEND_WAIT_US 50000

_Static_assert(1u << RING_WORDS_LOG2 == RING_WORDS, "ring size");
_Static_assert(RING_AT + RING_WORDS * 4 <= PM4_AT && PM4_AT + UCODE_SIZE <= PFP_AT &&
		       PFP_AT + UCODE_SIZE <= SCRATCH_AT && SCRATCH_FLUSHED < SHADERS_AT,
	       "GPU memory overlaps");

#ifdef HOST_TEST
extern uint8_t *a5xx_host_memory;
#define GPU_MEMORY a5xx_host_memory
#else
#define GPU_MEMORY ((uint8_t *)GPU_MEM_BASE)
#endif

static uint32_t write_ptr;
static bool running, stuck, ready, hung;
static volatile bool irq_seen;

static uint32_t gpu_read(uint32_t reg)
{
	return readl(GPU_REGS + reg * 4);
}

static void gpu_write(uint32_t reg, uint32_t value)
{
	writel(value, GPU_REGS + reg * 4);
}

static void gpu_write_address(uint32_t reg, uint32_t address)
{
	gpu_write(reg, address);
	gpu_write(reg + 1, 0);
}

static uint32_t smmu_read(uint32_t offset)
{
	return readl(SMMU_REGS + offset);
}

static void smmu_write(uint32_t offset, uint32_t value)
{
	writel(value, SMMU_REGS + offset);
}

volatile uint32_t *a5xx_memory(uint32_t offset)
{
	return (volatile uint32_t *)(void *)(GPU_MEMORY + offset);
}

uint32_t a5xx_address(uint32_t offset)
{
	return GPU_MEM_BASE + phys_offset + offset;
}

static bool branch_enable(uint32_t cbcr)
{
	writel(readl(cbcr) | CBCR_ENABLE, cbcr);
	if (reg_wait(cbcr, CBCR_OFF, 0, POWER_WAIT_US))
		return true;
	log_printf("gpu: clock %05lx stays off (%08lx)\n", cbcr - GCC(0), readl(cbcr));
	return false;
}

static void branch_disable(uint32_t cbcr)
{
	writel(readl(cbcr) & ~CBCR_ENABLE, cbcr);
	if (!reg_wait(cbcr, CBCR_OFF, CBCR_OFF, POWER_WAIT_US))
		log_printf("gpu: clock %05lx stays on (%08lx)\n", cbcr - GCC(0), readl(cbcr));
}

static bool domain_enable(uint32_t gdscr)
{
	uint32_t value = readl(gdscr) & ~(GDSC_HW_CONTROL | GDSC_SW_OVERRIDE);
	writel(value, gdscr);
	writel(value & ~GDSC_COLLAPSE, gdscr);
	dsb();
	delay_us(1);
	if (!reg_wait(gdscr, GDSC_ON, GDSC_ON, POWER_WAIT_US)) {
		log_printf("gpu: power domain %05lx stays off (%08lx)\n", gdscr - GCC(0),
			   readl(gdscr));
		return false;
	}
	delay_us(2);
	return true;
}

static void domain_disable(uint32_t gdscr)
{
	writel(readl(gdscr) | GDSC_COLLAPSE, gdscr);
	dsb();
	delay_us(1);
	if (!reg_wait(gdscr, GDSC_ON, 0, POWER_WAIT_US))
		log_printf("gpu: power domain %05lx stays on (%08lx)\n", gdscr - GCC(0),
			   readl(gdscr));
}

static bool core_clock_select(uint32_t source)
{
	writel(source, GCC_GFX3D_CFG);
	writel(readl(GCC_GFX3D_CMD) | RCG_UPDATE, GCC_GFX3D_CMD);
	if (reg_wait(GCC_GFX3D_CMD, RCG_UPDATE, 0, POWER_WAIT_US))
		return true;
	log_printf("gpu: core clock does not switch (%08lx)\n", readl(GCC_GFX3D_CMD));
	return false;
}

/* The GX domain powers up with the root of the core clock running. */
static bool core_clock_enable(void)
{
	writel(readl(GCC_GPLL_ENA_VOTE) | BIT(0), GCC_GPLL_ENA_VOTE);
	if (!reg_wait(GCC_GPLL0_STATUS, chip->gpll0_ready, chip->gpll0_ready, POWER_WAIT_US)) {
		log_printf("gpu: GPLL0 not locked (%08lx)\n", readl(GCC_GPLL0_STATUS));
		return false;
	}
	writel(readl(GCC_GFX3D_CMD) | RCG_ROOT_EN, GCC_GFX3D_CMD);
	if (!reg_wait(GCC_GFX3D_CMD, RCG_ROOT_OFF, 0, POWER_WAIT_US)) {
		log_printf("gpu: core clock root stays off (%08lx)\n", readl(GCC_GFX3D_CMD));
		return false;
	}
	return core_clock_select(GFX3D_200_MHZ);
}

static bool power_on_cx(void)
{
	if (!domain_enable(GCC_OXILI_CX))
		return false;
	writel(readl(GCC_OXILI_GFX3D) | CBCR_RETAIN, GCC_OXILI_GFX3D);
	return branch_enable(GCC_OXILI_AHB) && branch_enable(GCC_BIMC_GFX);
}

static bool power_on_gx(void)
{
	if (!core_clock_enable())
		return false;
	writel((readl(GCC_OXILI_GX) & ~GDSC_CLK_DIS_MASK) | GDSC_CLK_DIS_GX, GCC_OXILI_GX);
	if (!domain_enable(GCC_OXILI_GX))
		return false;
	return branch_enable(GCC_OXILI_GFX3D) && branch_enable(GCC_OXILI_AON) &&
	       branch_enable(GCC_OXILI_TIMER) && branch_enable(GCC_BIMC_GPU);
}

static bool bus_halt(void)
{
	gpu_write(VBIF_XIN_HALT_CTRL0, VBIF_XIN_ALL);
	return reg_wait(GPU_REGS + VBIF_XIN_HALT_CTRL1 * 4, VBIF_XIN_ALL, VBIF_XIN_ALL,
			HALT_WAIT_US);
}

static bool bus_quiesce(void)
{
	gpu_write(RBBM_INT_0_MASK, 0);
	if (bus_halt())
		return true;
	log_printf("gpu: bus interface busy (%08lx), resetting the GPU\n",
		   gpu_read(VBIF_XIN_HALT_CTRL1));
	gpu_write(RBBM_SW_RESET_CMD, 1);
	gpu_read(RBBM_SW_RESET_CMD);
	gpu_write(RBBM_SW_RESET_CMD, 0);
	return bus_halt();
}

/* Power taken away with transfers under way could hang the memory bus for
 * everything else, so a GPU that does not stop keeps its power. */
static void power_off(void)
{
	if (running && !bus_quiesce()) {
		stuck = true;
		log_printf("gpu: does not stop, left powered until a reboot\n");
		return;
	}
	running = false;
	branch_disable(GCC_BIMC_GPU);
	branch_disable(GCC_OXILI_TIMER);
	branch_disable(GCC_OXILI_AON);
	branch_disable(GCC_OXILI_GFX3D);
	domain_disable(GCC_OXILI_GX);
	if (!(readl(GCC_GFX3D_CMD) & RCG_ROOT_OFF))
		core_clock_select(GFX3D_XO);
	writel(readl(GCC_GFX3D_CMD) & ~RCG_ROOT_EN, GCC_GFX3D_CMD);
	branch_disable(GCC_BIMC_GFX);
	branch_disable(GCC_OXILI_AHB);
	domain_disable(GCC_OXILI_CX);
}

static bool smmu_find_stream(uint32_t stream, uint32_t *route)
{
	uint32_t id0 = smmu_read(SMMU_ID0);
	if (!(id0 & ID0_STREAM_MATCH)) {
		*route = smmu_read(SMMU_S2CR(stream));
		return true;
	}
	for (uint32_t i = 0; i < ID0_GROUPS(id0); i++) {
		uint32_t match = smmu_read(SMMU_SMR(i));
		if (!(match & SMR_VALID) || ((match ^ stream) & ~(match >> 16) & SMR_ID_MASK) != 0)
			continue;
		*route = smmu_read(SMMU_S2CR(i));
		return true;
	}
	return false;
}

static int smmu_find_bank(int *bank)
{
	uint32_t control = smmu_read(SMMU_CR0), route;
	*bank = -1;
	if (control & CR0_CLIENTPD)
		return 0;
	if (!smmu_find_stream(SMMU_STREAM, &route)) {
		log_printf("gpu: smmu: no group for stream %d, which %s, CR0 %08lx\n", SMMU_STREAM,
			   control & CR0_USFCFG ? "faults" : "passes", control);
		return control & CR0_USFCFG ? -EIO : 0;
	}
	if (S2CR_TYPE(route) == S2CR_BYPASS)
		return 0;
	uint32_t banks = ID1_BANKS(smmu_read(SMMU_ID1));
	if (S2CR_TYPE(route) != S2CR_TRANSLATE || S2CR_BANK(route) >= banks) {
		log_printf("gpu: smmu: stream %d faults, S2CR %08lx of %lu banks\n", SMMU_STREAM,
			   route, banks);
		return -EIO;
	}
	*bank = (int)S2CR_BANK(route);
	return 0;
}

static void smmu_report_bank(int bank)
{
	log_printf(
		"gpu: smmu: bank %d CBAR %08lx SCTLR %08lx FSR %08lx FAR %08lx FSYNR %08lx %08lx\n",
		bank, smmu_read(SMMU_CBAR(bank)), smmu_read(SMMU_BANK(bank) + BANK_SCTLR),
		smmu_read(SMMU_BANK(bank) + BANK_FSR), smmu_read(SMMU_BANK(bank) + BANK_FAR),
		smmu_read(SMMU_BANK(bank) + BANK_FSYNR0), smmu_read(SMMU_BANK(bank) + BANK_FSYNR1));
}

/* The settings of the vendor's tree. */
static void smmu_configure(void)
{
	static const struct a5xx_reg settings[] = {
		{ 0x6000, 0x00000270 }, { 0x6060, 0x00001055 }, { 0x6800, 0x00000006 },
		{ 0x6900, 0x000003ff }, { 0x6924, 0x00000204 }, { 0x6928, 0x00010800 },
		{ 0x6930, 0x00000400 }, { 0x6960, 0xffffffff }, { 0x6b64, 0x000a0000 },
		{ 0x6b68, 0x0aaab92a },
	};
	smmu_write(SMMU_MICRO_CTRL, smmu_read(SMMU_MICRO_CTRL) | MICRO_HALT);
	if (!reg_wait(SMMU_REGS + SMMU_MICRO_CTRL, MICRO_IDLE, MICRO_IDLE, MICRO_WAIT_US))
		log_printf("gpu: smmu: does not halt, micro %08lx\n", smmu_read(SMMU_MICRO_CTRL));
	for (unsigned i = 0; i < ARRAY_SIZE(settings); i++)
		smmu_write(settings[i].reg, settings[i].value);
	smmu_write(SMMU_MICRO_CTRL, smmu_read(SMMU_MICRO_CTRL) & ~MICRO_HALT);
}

/* A fault ends the transfer rather than stalling it, which would hold up the
 * power down. */
static int smmu_bypass(void)
{
	int bank, ret = smmu_find_bank(&bank);
	if (ret || bank < 0)
		return ret;
	uint32_t sctlr = SMMU_BANK(bank) + BANK_SCTLR, fsr = SMMU_BANK(bank) + BANK_FSR;
	uint32_t before = smmu_read(sctlr);
	uint32_t wanted = (before & ~(SCTLR_M | SCTLR_CFCFG)) | SCTLR_HUPCF;
	smmu_write(fsr, smmu_read(fsr));
	smmu_write(sctlr, wanted);
	dsb();
	uint32_t after = smmu_read(sctlr);
	if (!(after & SCTLR_M))
		return 0;
	log_printf("gpu: smmu: the secure world refuses the bypass, bank %d SCTLR %08lx\n", bank,
		   after);
	return -EIO;
}

static int power_on(void)
{
	if (!power_on_cx())
		return -EIO;
	int ret = scm_restore_sec_cfg(SMMU_TZ_DEVICE, 0);
	if (ret) {
		log_printf("gpu: smmu: no configuration from the secure world (%d)\n", ret);
		return -EIO;
	}
	if (!power_on_gx())
		return -EIO;
	uint32_t version = gpu_read(VBIF_VERSION);
	if (version && version != ~0u)
		return 0;
	log_printf("gpu: no answer, VBIF version %08lx\n", version);
	return -EIO;
}

static uint32_t odd_parity(uint32_t value)
{
	value ^= value >> 16;
	value ^= value >> 8;
	value ^= value >> 4;
	return 0x9669u >> (value & 0xf) & 1;
}

uint32_t a5xx_packet4(uint32_t reg, uint32_t count)
{
	return 0x40000000u | odd_parity(reg) << 27 | (reg & 0x3ffff) << 8 | odd_parity(count) << 7 |
	       count;
}

uint32_t a5xx_packet7(uint32_t opcode, uint32_t count)
{
	return 0x70000000u | odd_parity(opcode) << 23 | (opcode & 0x7f) << 16 |
	       odd_parity(count) << 15 | count;
}

void a5xx_emit(uint32_t value)
{
	a5xx_memory(RING_AT)[write_ptr] = value;
	write_ptr = (write_ptr + 1) % RING_WORDS;
}

void a5xx_emit_reg(uint32_t reg, uint32_t value)
{
	a5xx_emit(a5xx_packet4(reg, 1));
	a5xx_emit(value);
}

void a5xx_emit_address(uint32_t offset)
{
	a5xx_emit(a5xx_address(offset));
	a5xx_emit(0);
}

static void report_stuck(const char *what)
{
	log_printf("gpu: %s: rptr %lu of %lu, status %08lx int %08lx ahb %08lx\n", what,
		   gpu_read(CP_RB_RPTR), write_ptr, gpu_read(RBBM_STATUS),
		   gpu_read(RBBM_INT_0_STATUS), gpu_read(RBBM_AHB_ERROR_STATUS));
	log_printf("gpu: %s: cp int %08lx fault %08lx protect %08lx, smmu GFSR %08lx\n", what,
		   gpu_read(CP_INTERRUPT_STATUS), gpu_read(CP_HW_FAULT),
		   gpu_read(CP_PROTECT_STATUS), smmu_read(SMMU_GFSR));
	int bank;
	if (!smmu_find_bank(&bank) && bank >= 0)
		smmu_report_bank(bank);
}

static bool gpu_is_idle(void)
{
	return gpu_read(CP_RB_RPTR) == write_ptr && !(gpu_read(RBBM_STATUS) & ~RBBM_STATUS_HI_BUSY);
}

static int submit(const char *what)
{
	uint32_t start_t = time_us();
	dsb();
	gpu_write(CP_RB_WPTR, write_ptr);
	while (!gpu_is_idle())
		if (time_us() - start_t > IDLE_WAIT_US) {
			report_stuck(what);
			return -ETIMEDOUT;
		}
	uint32_t errors = gpu_read(RBBM_INT_0_STATUS) & RBBM_INT_ERRORS;
	if (errors)
		log_printf("gpu: %s: errors %08lx\n", what, errors);
	return 0;
}

static int wait_written(void)
{
	uint32_t start_t = time_us();
	while (*a5xx_memory(SCRATCH_VALUE) != VALUE_WRITTEN)
		if (time_us() - start_t > MEMORY_WAIT_US) {
			log_printf("gpu: memory reads %08lx, not %08x\n",
				   *a5xx_memory(SCRATCH_VALUE), VALUE_WRITTEN);
			report_stuck("CP_MEM_WRITE");
			return -EIO;
		}
	return 0;
}

void a5xx_ring_kick(void)
{
	dsb();
	gpu_write(CP_RB_WPTR, write_ptr);
}

static bool ring_has_room(uint32_t count)
{
	uint32_t read_ptr = gpu_read(CP_RB_RPTR);
	return (read_ptr + RING_WORDS - write_ptr - 1) % RING_WORDS >= count;
}

void a5xx_ring_reserve(uint32_t count)
{
	if (hung || ring_has_room(count))
		return;
	a5xx_ring_kick();
	uint32_t start_t = time_us();
	while (!ring_has_room(RING_WORDS / 2))
		if (time_us() - start_t > SPACE_WAIT_US) {
			hung = true;
			report_stuck("ring full");
			return;
		}
}

/* The interrupts stay off between the check and WFI, so that the GPU's
 * still wakes it. Without one so far the fence is only watched. */
bool a5xx_fence_wait(uint32_t value)
{
	if (!ready)
		return false;
	uint32_t start_t = time_us();
	while (!hung) {
		irq_disable();
		bool done = *a5xx_memory(SCRATCH_FENCE) == value;
		if (!done && irq_seen)
			wfi();
		irq_enable();
		if (done)
			return true;
		if (time_us() - start_t > FENCE_WAIT_US) {
			hung = true;
			report_stuck("draw");
		}
	}
	return false;
}

/* The first word of a file is not part of the microcode. */
static int load_microcode(const char *name, uint32_t offset)
{
	uint32_t size;
	const uint32_t *file = firmware_get(name, &size);
	if (!file || size < 16 || size % 4 || size - 4 > UCODE_SIZE) {
		log_printf("gpu: %s: %s\n", name, file ? "bad size" : "not found");
		return file ? -EINVAL : -ENODEV;
	}
	for (uint32_t i = 1; i < size / 4; i++)
		a5xx_memory(offset)[i - 1] = file[i];
	return 0;
}

static uint32_t microcode_version(uint32_t offset)
{
	uint32_t first = a5xx_memory(offset)[0], third = a5xx_memory(offset)[2];
	if ((first & 0xf) != 0xa)
		return first;
	return (first & ~0xfffu) | (third & 0xfff000) >> 12;
}

static void gpu_modify(uint32_t reg, uint32_t clear, uint32_t set)
{
	gpu_write(reg, (gpu_read(reg) & ~clear) | set);
}

static void configure(void)
{
	static const struct a5xx_reg settings[] = {
		{ VBIF_XIN_HALT_CTRL0, 0 },
		{ CP_ADDR_MODE_CNTL, 1 },
		{ VSC_ADDR_MODE_CNTL, 1 },
		{ GRAS_ADDR_MODE_CNTL, 1 },
		{ RB_ADDR_MODE_CNTL, 1 },
		{ PC_ADDR_MODE_CNTL, 1 },
		{ HLSQ_ADDR_MODE_CNTL, 1 },
		{ VFD_ADDR_MODE_CNTL, 1 },
		{ VPC_ADDR_MODE_CNTL, 1 },
		{ UCHE_ADDR_MODE_CNTL, 1 },
		{ SP_ADDR_MODE_CNTL, 1 },
		{ TPL1_ADDR_MODE_CNTL, 1 },
		{ RBBM_SECVID_TSB_ADDR_MODE_CNTL, 1 },
		{ VBIF_ROUND_ROBIN_QOS_ARB, 0x00000003 },
		{ RBBM_PERFCTR_GPU_BUSY_MASKED, 0xffffffff },
		{ RBBM_AHB_CNTL0, 0x00000001 },
		{ RBBM_INTERFACE_HANG_INT_CNTL, BIT(30) | 0x3ffff },
		{ RBBM_PERFCTR_CNTL, 0x00000001 },
		{ UCHE_CACHE_WAYS, 0x00000002 },
		{ UCHE_TRAP_BASE_LO, 0xffff0000 },
		{ UCHE_TRAP_BASE_HI, 0x0001ffff },
		{ UCHE_WRITE_THRU_BASE_LO, 0xffff0000 },
		{ UCHE_WRITE_THRU_BASE_HI, 0x0001ffff },
		{ UCHE_GMEM_RANGE_MIN_LO, GMEM_BASE },
		{ UCHE_GMEM_RANGE_MIN_HI, 0 },
		{ UCHE_GMEM_RANGE_MAX_LO, GMEM_BASE + GMEM_SIZE - 1 },
		{ UCHE_GMEM_RANGE_MAX_HI, 0 },
		{ CP_MEQ_THRESHOLDS, 0x00000020 },
		{ CP_MERCIU_SIZE, 0x00000400 },
		{ CP_ROQ_THRESHOLDS_2, 0x40000030 },
		{ CP_ROQ_THRESHOLDS_1, 0x20100d0a },
		{ PC_DBG_ECO_CNTL, 0x100 << 11 | 0x100 << 22 },
		{ UCHE_MODE_CNTL, BIT(29) },
		{ CP_CHICKEN_DBG, 0x02000000 },
		{ RBBM_AHB_CNTL1, 0xa6ffffff },
		{ RBBM_AHB_CNTL2, 0x0000003f },
		{ TPL1_MODE_CNTL, BANK_BIT << 7 },
		{ RB_MODE_CNTL, BANK_BIT << 1 },
	};
	for (unsigned i = 0; i < ARRAY_SIZE(settings); i++)
		gpu_write(settings[i].reg, settings[i].value);
	if (microcode_version(PFP_AT) >= PFP_TWO_PASS_USE_WFI)
		gpu_modify(PC_DBG_ECO_CNTL, 0, PC_TWO_PASS_USE_WFI);
	gpu_modify(RB_DBG_ECO_CNTL, 0, RB_DP2_CLOCK_GATE_OFF);
	gpu_modify(VPC_DBG_ECO_CNTL, 0, VPC_FLAT_OPT_OFF | VPC_LMLOADKILL_OFF);
	gpu_modify(HLSQ_DBG_ECO_CNTL, HLSQ_LMLOADKILL, 0);
	gpu_write(RBBM_INT_CLEAR_CMD, 0xffffffff);
	gpu_write(RBBM_INT_0_MASK, RBBM_INT_ERRORS);
}

static void emit_me_init(void)
{
	static const uint32_t ordinals[] = {
		0x0000002f,                /* which of the following are given */
		0x00000003,                /* several 3D and 2D contexts */
		0x20000000,                /* error detection */
		0,          0, 0x0000000b, /* workarounds for this microcode */
		0,          0,
	};
	a5xx_emit(a5xx_packet7(CP_ME_INIT, ARRAY_SIZE(ordinals)));
	for (unsigned i = 0; i < ARRAY_SIZE(ordinals); i++)
		a5xx_emit(ordinals[i]);
}

static void emit_mem_write(uint32_t offset, uint32_t value)
{
	a5xx_emit(a5xx_packet7(CP_MEM_WRITE, 3));
	a5xx_emit_address(offset);
	a5xx_emit(value);
	a5xx_emit(a5xx_packet7(CP_WAIT_MEM_WRITES, 0));
}

static int ring_start(void)
{
	smmu_configure();
	int ret = smmu_bypass();
	if (ret || (ret = load_microcode("a530_pm4.fw", PM4_AT)) ||
	    (ret = load_microcode("a530_pfp.fw", PFP_AT)))
		return ret;

	configure();
	for (unsigned i = 0; i < RING_WORDS; i++)
		a5xx_memory(RING_AT)[i] = 0;
	*a5xx_memory(SCRATCH_READ_PTR) = 0;
	*a5xx_memory(SCRATCH_VALUE) = VALUE_UNWRITTEN;
	write_ptr = 0;
	hung = irq_seen = false;
	gpu_write_address(CP_RB_RPTR_ADDR, a5xx_address(SCRATCH_READ_PTR));
	/* The size is the logarithm of its 64-bit words. */
	gpu_write(CP_RB_CNTL, CP_RB_CNTL_NO_UPDATE | CP_RB_CNTL_BLOCK_4 | (RING_WORDS_LOG2 - 1));
	gpu_write_address(CP_RB_BASE, a5xx_address(RING_AT));
	gpu_write_address(CP_PM4_INSTR_BASE, a5xx_address(PM4_AT));
	gpu_write_address(CP_PFP_INSTR_BASE, a5xx_address(PFP_AT));
	dsb();

	running = true;
	gpu_write(CP_ME_CNTL, 0);
	emit_me_init();
	if ((ret = submit("CP_ME_INIT")))
		return ret;

	/* The GPU starts in secure mode. */
	gpu_write(RBBM_SECVID_TRUST_CNTL, 0);
	emit_mem_write(SCRATCH_VALUE, VALUE_WRITTEN);
	ret = submit("CP_MEM_WRITE");
	return ret ? ret : wait_written();
}

static void gpu_irq(void)
{
	gpu_write(RBBM_INT_CLEAR_CMD, gpu_read(RBBM_INT_0_STATUS));
	irq_seen = true;
}

bool a5xx_resume(void)
{
	if (stuck || ready)
		return ready;
	int ret = power_on();
	if (!ret)
		ret = ring_start();
	if (ret) {
		log_printf("gpu: the Adreno 504 does not start (%d)\n", ret);
		power_off();
		return false;
	}
	a5xx_draw_start();
	gpu_write(RBBM_INT_CLEAR_CMD, 0xffffffff);
	gpu_write(RBBM_INT_0_MASK, RBBM_INT_CACHE_FLUSH);
	irq_attach(IRQ_GPU, gpu_irq);
	ready = true;
	return true;
}

/* The interrupt goes first: its handler reads registers, which hangs the
 * bus once the GPU is off. */
void a5xx_suspend(void)
{
	if (!ready)
		return;
	ready = false;
	uint32_t start_t = time_us();
	while (!hung && !gpu_is_idle() && time_us() - start_t < SUSPEND_WAIT_US)
		;
	irq_mask(IRQ_GPU);
	power_off();
}

bool a5xx_is_ready(void)
{
	return ready && !hung;
}
