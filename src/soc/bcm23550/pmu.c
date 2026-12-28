/* BCM59054 on the power manager's shared PMU I2C sequencer. */
#include <string.h>
#include "asteroid.h"
#include "civil.h"

#define PWR_PC           (PWRMGR_BASE + 0x4028)
#define PWR_IRQ_STATUS   (PWRMGR_BASE + 0x40a0)
#define PWR_IRQ_MASK     (PWRMGR_BASE + 0x40a4)
#define PWR_I2C_ENABLE   (PWRMGR_BASE + 0x4100)
#define PWR_CMD_BANK0    (PWRMGR_BASE + 0x4104)
#define PWR_SW_CMD       (PWRMGR_BASE + 0x41b8)
#define PWR_APB_READ     (PWRMGR_BASE + 0x41cc)
#define PWR_CMD_BANK1    (PWRMGR_BASE + 0x4280)
#define SEQ_ENABLE       BIT(0)
#define SEQ_DONE         BIT(0)
#define SEQ_BUSY         BIT(12)
#define SEQ_TRIGGER_MASK (0xfu << 8)
#define SEQ_START_MASK   (0x7fu << 16)
#define PC3              BIT(3)
#define PC3_OVERRIDE     BIT(7)
#define SEQ_TRIES        50
#define SEQ_POLL_US      200
#define PMU_IO_TRIES     10

#define BSC_CS          (PMU_BSC_BASE + 0x20)
#define BSC_TIM         (PMU_BSC_BASE + 0x24)
#define BSC_DAT         (PMU_BSC_BASE + 0x28)
#define BSC_TOUT        (PMU_BSC_BASE + 0x2c)
#define BSC_RCM         (PMU_BSC_BASE + 0x30)
#define BSC_RCP         (PMU_BSC_BASE + 0x34)
#define BSC_TXFCR       (PMU_BSC_BASE + 0x3c)
#define BSC_IER         (PMU_BSC_BASE + 0x44)
#define BSC_ISR         (PMU_BSC_BASE + 0x48)
#define BSC_CLKEN       (PMU_BSC_BASE + 0x4c)
#define BSC_HSTIM       (PMU_BSC_BASE + 0x58)
#define BSC_PADCTL      (PMU_BSC_BASE + 0x5c)
#define BSC_NOACK       BIT(0)
#define BSC_ERR         BIT(2)
#define BSC_SES_DONE    BIT(3)
#define BSC_CMDBUSY     BIT(7)
#define BSC_HS_MODE     BIT(15)
#define BSC_PAD_DISABLE BIT(2)
#define BSC_CS_IDLE     0xc1
#define BSC_CS_START    0xc3
#define BSC_CS_STOP     0xc5

#define PMU_BSC_CLKGATE 0x418
#define PMU_BSC_SW      (BIT(1) | BIT(3))
#define PMU_BSC_HYST    0xf00u

#define PMU_GPIO_IRQ     29
#define PMUINT_PAD       0x174
#define PMU_INT_BASE     0x20
#define PMU_MASK_BASE    0x30
#define PMU_INTS         16
#define PMU_I2CCTRL1     0x10
#define FIFO_EMPTY       BIT(0)
#define FIFO_FULL        BIT(1)
#define PMU_ENV2         0xea
#define ENV2_CHARGER     BIT(0)
#define ENV2_USB_VALID   BIT(7)
#define PMU_ENV4         0xec
#define ENV4_VBUS        BIT(0)
#define PMU_ENV5         0xed
#define ENV5_PONKEYB     BIT(3)
#define PONKEY_EDGES     (BIT(0) | BIT(1))
#define VBUS_CABLE_EDGES (BIT(0) | BIT(1))
#define VBUS_VALID_EDGES (BIT(0) | BIT(4))
#define OTGCTRL1         0x40
#define OTG_ON           0xd8
#define OTG_REST         0x18

enum seq_slot {
	READ_START = 2,
	READ_SLAVE_W = 8,
	READ_REGISTER = 10,
	READ_SLAVE_R = 16,
	WRITE_START = 25,
	WRITE_SLAVE = 31,
	WRITE_REGISTER = 33,
	WRITE_VALUE = 35,
	CLEAR_BSC_ISR = 37,
	TOGGLE_PC3 = 42,
	SEQ_END = 43,
	MMSR_START = 64,
	CSR_START = 80,
	MMSR_SLEEP = 95,
	MMSR_WAKE = 97,
	CSR_SLEEP = 99,
	CSR_WAKE = 101,
	LAST_END = 103,
};

#define CMD(op, data) (((op) << 8) | (data))
#define ADDR(reg)     CMD(0, reg)
#define DATA(val)     CMD(1, val)
#define SEND(val)     CMD(2, val)
#define WAIT(ticks)   CMD(6, ticks)
#define PINS(val)     CMD(8, val)
#define END           CMD(7, 0)

/* HS sequence and hardware voltage entry points from the Java register
 * trace in sequencer_ucode.c and pm_params.c. */
static const uint16_t commands[LAST_END + 1] = {
	[1] = CMD(0xe, 0),
	[READ_START] = ADDR(0x5c),
	DATA(0),
	ADDR(0x20),
	DATA(0x0b),
	WAIT(6),
	DATA(1),
	[READ_SLAVE_W] = SEND(0x10),
	WAIT(6),
	[READ_REGISTER] = SEND(0),
	WAIT(6),
	ADDR(0x20),
	DATA(0x0b),
	WAIT(6),
	DATA(1),
	[READ_SLAVE_R] = SEND(0x11),
	WAIT(6),
	ADDR(0x20),
	DATA(0x0f),
	WAIT(0x20),
	DATA(1),
	CMD(0xa, 0),
	ADDR(CLEAR_BSC_ISR),
	CMD(0xf, CLEAR_BSC_ISR),
	[WRITE_START] = ADDR(0x5c),
	DATA(0),
	ADDR(0x20),
	DATA(0x0b),
	WAIT(6),
	DATA(1),
	[WRITE_SLAVE] = SEND(0x10),
	WAIT(6),
	[WRITE_REGISTER] = SEND(0),
	WAIT(6),
	[WRITE_VALUE] = SEND(0xc0),
	WAIT(6),
	[CLEAR_BSC_ISR] = CMD(0xb, 0x48),
	ADDR(0x48),
	DATA(0xff),
	ADDR(0x5c),
	DATA(4),
	[TOGGLE_PC3] = PINS(0x88),
	[SEQ_END] = END,
	[MMSR_START] = PINS(0x22),
	ADDR(0x5c),
	DATA(0),
	ADDR(0x20),
	DATA(0x0b),
	WAIT(6),
	DATA(1),
	SEND(0x10),
	WAIT(6),
	SEND(0xc9),
	WAIT(6),
	CMD(3, 0),
	WAIT(0x25),
	ADDR(0x5c),
	DATA(4),
	END,
	[CSR_START] = ADDR(0x5c),
	DATA(0),
	ADDR(0x20),
	DATA(0x0b),
	WAIT(6),
	DATA(1),
	SEND(0x10),
	WAIT(6),
	SEND(0xc0),
	WAIT(6),
	CMD(3, 0),
	WAIT(0x25),
	ADDR(0x5c),
	DATA(4),
	END,
	[MMSR_SLEEP] = PINS(0x30),
	END,
	[MMSR_WAKE] = PINS(0x22),
	END,
	[CSR_SLEEP] = PINS(0x50),
	END,
	[CSR_WAKE] = PINS(0x44),
	WAIT(200),
	[LAST_END] = END,
};

static bool bus_ready, pmu_found, fifo_pending;
static bool irq_configured, key_down, key_pending, vbus_cached, vbus_pending;
static volatile bool irq_pending;
static volatile uint32_t irq_ms;
static uint32_t key_edge_ms;
static void (*charger_cb)(uint8_t, uint8_t, uint8_t, uint8_t);
static uint8_t charger_trims[3];
static bool trims_saved, trims_pending;
static bool otg_auto, otg_resting;

static uint32_t command_reg(unsigned slot)
{
	return slot < 64 ? PWR_CMD_BANK0 + 4 * (slot / 2) : PWR_CMD_BANK1 + 4 * ((slot - 64) / 2);
}

static void command_data(unsigned slot, uint8_t data)
{
	uint32_t addr = command_reg(slot);
	unsigned shift = (slot & 1) * 12;
	writel((readl(addr) & ~(0xffu << shift)) | ((uint32_t)data << shift), addr);
}

static void voltage_pointer(unsigned domain, unsigned other, unsigned zero, unsigned sleep,
			    unsigned wake)
{
	uint32_t ptr = (2u << 28) | ((wake & 63) << 22) | (1u << 18) | ((sleep & 63) << 12) |
		       ((zero & 63) << 6) | (other & 63);
	uint32_t bank = ((wake >> 6) << 12) | ((sleep >> 6) << 8) | ((zero >> 6) << 4) |
			(other >> 6);
	writel(ptr, PWRMGR_BASE + 0x4008 + 4 * domain);
	writel(bank, PWRMGR_BASE + 0x41c0 + 4 * domain);
}

static void load_commands(void)
{
	for (unsigned slot = 0; slot < ARRAY_SIZE(commands); slot += 2)
		writel(commands[slot] | ((uint32_t)commands[slot + 1] << 12), command_reg(slot));
	voltage_pointer(0, MMSR_START, MMSR_SLEEP, MMSR_SLEEP, MMSR_WAKE);
	voltage_pointer(1, CSR_START, CSR_SLEEP, CSR_START, CSR_WAKE);
}

static uint32_t bsc_session(void)
{
	for (unsigned i = 0; i < 2000; i++) {
		uint32_t status = readl(BSC_ISR);
		if (!(status & BSC_CMDBUSY) && (status & (BSC_SES_DONE | BSC_ERR))) {
			writel(status & 0xff, BSC_ISR);
			return status;
		}
		delay_us(5);
	}
	return BSC_ERR;
}

/* The sequencer sends repeated STARTs and leaves the bus in HS mode.
 * The master code is sent once, with the sequencer paused. */
static bool bsc_enter_hs(void)
{
	writel(0, BSC_IER);
	writel(0xec, BSC_TIM);
	writel(0x43, BSC_CLKEN);
	writel(0x7ff, BSC_TOUT);
	writel(0, BSC_PADCTL);
	if ((readl(BSC_HSTIM) & BSC_HS_MODE) && (readl(BSC_CS) & BIT(0))) {
		writel(0x24, BSC_HSTIM);
		writel(0xff, BSC_ISR);
		writel(BSC_CS_STOP, BSC_CS);
		if (bsc_session() & BSC_ERR)
			goto failed;
	}
	writel(0x80, BSC_TXFCR);
	writel(0, BSC_TXFCR);
	writel(0x02, BSC_RCM);
	writel(0x89, BSC_RCP);
	writel(0x24, BSC_HSTIM);
	writel(0xff, BSC_ISR);
	writel(BSC_CS_IDLE, BSC_CS);
	writel(BSC_CS_START, BSC_CS);
	uint32_t status = bsc_session();
	if (!(status & (BSC_ERR | BSC_NOACK))) {
		writel(BSC_CS_IDLE, BSC_CS);
		writel(0x0d, BSC_DAT);
		status = bsc_session();
		if ((status & (BSC_ERR | BSC_NOACK)) == BSC_NOACK) {
			writel(0xc3, BSC_CLKEN);
			writel(0, BSC_TOUT);
			writel(BSC_HS_MODE | 0x24, BSC_HSTIM);
			writel(BSC_PAD_DISABLE, BSC_PADCTL);
			return true;
		}
	}
failed:
	writel(BSC_CS_STOP, BSC_CS);
	bsc_session();
	writel(BSC_CS_IDLE, BSC_CS);
	writel(BSC_PAD_DISABLE, BSC_PADCTL);
	return false;
}

static bool init_bus(void)
{
	const uint32_t ccu = KHUBAON_CCU_BASE;
	const uint32_t gate = PMU_BSC_CLKGATE;
	if (!ccu_policy_mask(ccu, 0x10, BIT(8), true))
		return false;
	ccu_unlock(ccu);
	writel(readl(ccu + gate) | PMU_BSC_SW, ccu + gate);
	ccu_lock(ccu);
	if (!ccu_gate(ccu, gate, BIT(0) | BIT(2), BIT(16) | BIT(18), true))
		return false;

	uint32_t spare = CHIPREG_BASE + 0x08;
	writel(readl(spare) | BIT(20) | BIT(22), spare);
	uint32_t enable = readl(PWR_I2C_ENABLE);
	if (enable & SEQ_ENABLE) {
		if (!reg_wait(PWR_SW_CMD, SEQ_BUSY, 0, 1000))
			return false;
		writel(enable & ~SEQ_ENABLE, PWR_I2C_ENABLE);
	}
	if (!(readl(BSC_HSTIM) & BSC_HS_MODE) || !(readl(BSC_CS) & BIT(0)) ||
	    (readl(ccu + 0xa04) & 0x7b)) {
		if ((enable & SEQ_ENABLE) && !(readl(PWR_PC) & PC3)) {
			writel(enable, PWR_I2C_ENABLE);
			return false;
		}
		ccu_unlock(ccu);
		writel(readl(ccu + 0xa04) & ~0x7bu, ccu + 0xa04);
		ccu_lock(ccu);
		ccu_div_trigger(ccu, 0xa40, BIT(0));

		/* Select the BSC function and clear slew on its two pads. */
		pad_write(0x16c, pad_read(0x16c) & ~0x718u);
		pad_write(0x170, pad_read(0x170) & ~0x718u);
		if (!bsc_enter_hs()) {
			writel(enable, PWR_I2C_ENABLE);
			return false;
		}
	}
	load_commands();
	ccu_unlock(ccu);
	writel((readl(ccu + gate) & ~PMU_BSC_SW) | PMU_BSC_HYST, ccu + gate);
	ccu_lock(ccu);
	writel(readl(PWR_IRQ_MASK) & ~SEQ_DONE, PWR_IRQ_MASK);
	writel(enable | SEQ_ENABLE, PWR_I2C_ENABLE);
	return true;
}

/* Only the GPIO flag is touched in interrupt context. All PMU callers
 * use the sequencer from the main loop, including during shutdown. */
static int sequence(unsigned start)
{
	for (unsigned attempt = 0; attempt < SEQ_TRIES; attempt++) {
		writel(SEQ_DONE, PWR_IRQ_STATUS);
		uint32_t pc3 = readl(PWR_PC) & PC3;
		command_data(TOGGLE_PC3, pc3 ? PC3_OVERRIDE : PC3_OVERRIDE | PC3);
		uint32_t ctrl = readl(PWR_SW_CMD);
		unsigned trigger = ((ctrl & SEQ_TRIGGER_MASK) >> 8) % 15 + 1;
		ctrl = (ctrl & ~(SEQ_TRIGGER_MASK | SEQ_START_MASK)) | (trigger << 8);

		uint32_t flags = irq_save();
		writel(ctrl | (start << 16), PWR_SW_CMD);
		/* Dismiss the fake interrupt and send a late trigger to END. */
		(void)readl(PWR_IRQ_STATUS);
		writel(SEQ_DONE, PWR_IRQ_STATUS);
		writel(ctrl | (LAST_END << 16), PWR_SW_CMD);
		irq_restore(flags);

		for (unsigned us = 0; us < SEQ_POLL_US; us += 5) {
			if (readl(PWR_IRQ_STATUS) & SEQ_DONE) {
				writel(SEQ_DONE, PWR_IRQ_STATUS);
				if ((readl(PWR_PC) & PC3) != pc3)
					return readl(PWR_APB_READ) & BSC_NOACK ? -EBUSY : 0;
			}
			delay_us(5);
		}
		if (attempt + 1 < SEQ_TRIES)
			delay_us(90);
	}
	return -ETIMEDOUT;
}

static uint8_t slave_write(uint8_t map)
{
	return map ? 0x18 : 0x10;
}

static int sequence_read(uint8_t map, uint8_t reg, uint8_t *val)
{
	uint8_t slave = slave_write(map);
	command_data(READ_SLAVE_W, slave);
	command_data(READ_REGISTER, reg);
	command_data(READ_SLAVE_R, slave | 1);
	int ret = sequence(READ_START);
	if (!ret)
		*val = (uint8_t)readl(PWR_SW_CMD);
	return ret;
}

static int fifo_wait(bool writing)
{
	if (!fifo_pending)
		return 0;
	uint8_t fifo;
	int ret = sequence_read(0, PMU_I2CCTRL1, &fifo);
	if (ret)
		return ret;
	if (fifo & FIFO_EMPTY)
		fifo_pending = false;
	return (writing ? !(fifo & FIFO_FULL) : !fifo_pending) ? 0 : -EBUSY;
}

int bcmpmu_read(uint8_t map, uint8_t reg, uint8_t *val)
{
	if (!bus_ready || map > 1 || !val || in_irq())
		return -EINVAL;
	for (unsigned i = 0; i < PMU_IO_TRIES; i++) {
		int ret = fifo_wait(false);
		if (!ret)
			ret = sequence_read(map, reg, val);
		if (ret != -EBUSY)
			return ret;
		delay_us(10);
	}
	return -EBUSY;
}

int bcmpmu_write(uint8_t map, uint8_t reg, uint8_t val)
{
	if (!bus_ready || map > 1 || in_irq())
		return -EINVAL;
	for (unsigned i = 0; i < PMU_IO_TRIES; i++) {
		int ret = fifo_wait(true);
		if (!ret) {
			command_data(WRITE_SLAVE, slave_write(map));
			command_data(WRITE_REGISTER, reg);
			command_data(WRITE_VALUE, val);
			/* Even a failed sequence may have queued the PMU write. */
			fifo_pending = true;
			ret = sequence(WRITE_START);
		}
		if (ret != -EBUSY)
			return ret;
		delay_us(10);
	}
	return -EBUSY;
}

int bcmpmu_update(uint8_t map, uint8_t reg, uint8_t mask, uint8_t val)
{
	if (mask == 0xff)
		return bcmpmu_write(map, reg, val);
	uint8_t old;
	int ret = bcmpmu_read(map, reg, &old);
	if (ret)
		return ret;
	uint8_t next = (old & ~mask) | (val & mask);
	return next == old ? 0 : bcmpmu_write(map, reg, next);
}

uint8_t pmic_read(uint32_t addr)
{
	uint8_t val = 0xff;
	if (addr <= PMIC_ADDR_MAX)
		bcmpmu_read(addr >> 8, (uint8_t)addr, &val);
	return val;
}

void pmic_write(uint32_t addr, uint8_t val)
{
	if (addr <= PMIC_ADDR_MAX)
		bcmpmu_write(addr >> 8, (uint8_t)addr, val);
}

/* Encoded addresses of PMCTRL1. IOSR2 also uses two 2-bit mode bytes
 * on the BCM59054. Its next neighbour, 0x7e, belongs to the CSR. */
static const uint16_t rail_modes[] = {
	[PMU_REG_CAM1] = 0x062,  [PMU_REG_CAM2] = 0x064, [PMU_REG_USB] = 0x076,
	[PMU_REG_VIB] = 0x078,   [PMU_REG_GP1] = 0x157,  [PMU_REG_GP2] = 0x159,
	[PMU_REG_GP3] = 0x15b,   [PMU_REG_RF] = 0x060,   [PMU_REG_SIM1] = 0x066,
	[PMU_REG_SIM2] = 0x068,  [PMU_REG_SD] = 0x06a,   [PMU_REG_SDX] = 0x06c,
	[PMU_REG_MMC1] = 0x06e,  [PMU_REG_MMC2] = 0x070, [PMU_REG_AUD] = 0x072,
	[PMU_REG_MIC] = 0x074,   [PMU_REG_LV1] = 0x116,  [PMU_REG_LV2] = 0x118,
	[PMU_REG_IOSR2] = 0x07c,
};

static int regulator_mode(uint32_t id, uint8_t pmctrl1, uint8_t pmctrl2)
{
	if (!pmu_found || id == 0 || id >= ARRAY_SIZE(rail_modes))
		return -EINVAL;
	uint16_t addr = rail_modes[id];
	int first = bcmpmu_write(addr >> 8, (uint8_t)addr, pmctrl1);
	int second = bcmpmu_write(addr >> 8, (uint8_t)(addr + 1), pmctrl2);
	/* Drain the last write before the consumer uses the supply. */
	uint8_t first_mode, second_mode;
	if (first || second || bcmpmu_read(addr >> 8, (uint8_t)addr, &first_mode) ||
	    bcmpmu_read(addr >> 8, (uint8_t)(addr + 1), &second_mode))
		return -EIO;
	return first_mode == pmctrl1 && second_mode == pmctrl2 ? 0 : -EIO;
}

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	/* Low power in PMU states 0-1, on in 2-7. */
	return regulator_mode(regulator, regulator == PMU_REG_CAM2 ? 0x05 : 0, 0);
}

int regulator_disable(uint32_t regulator)
{
	return regulator_mode(regulator, 0xaa, 0xaa);
}

static void log_rails(void)
{
	static const struct {
		const char *name;
		uint8_t id, vout;
	} rails[] = {
		{ "cam1", PMU_REG_CAM1, 0x97 }, { "cam2", PMU_REG_CAM2, 0x98 },
		{ "gp1", PMU_REG_GP1, 0x1a },   { "usb", PMU_REG_USB, 0xa1 },
		{ "vib", PMU_REG_VIB, 0xa2 },
	};

	for (unsigned i = 0; i < ARRAY_SIZE(rails); i++) {
		uint16_t addr = rail_modes[rails[i].id];
		uint8_t vout, first, second;
		if (bcmpmu_read(addr >> 8, rails[i].vout, &vout) ||
		    bcmpmu_read(addr >> 8, (uint8_t)addr, &first) ||
		    bcmpmu_read(addr >> 8, (uint8_t)(addr + 1), &second)) {
			log_printf("pmu: %s rail read failed\n", rails[i].name);
			continue;
		}
		log_printf("pmu: %s ctrl %02x mode %02x/%02x\n", rails[i].name, vout, first,
			   second);
	}
}

/* PMCTRL1-4 cover PMU states 0-1, 2-3, 4-5 and 6-7. Low power puts out
 * the second voltage word. */
static bool set_switcher_modes(void)
{
	static const struct {
		const char *name;
		uint8_t pmctrl, vout2, low_power;
		uint8_t modes[4];
	} switchers[] = {
		{ "csr", 0x7e, 0, 0, { 0x12, 0x12, 0x00, 0x00 } },
		{ "mmsr", 0x8a, 0xca, 0x0d, { 0x09, 0x00, 0x09, 0x00 } },
		{ "sdsr2", 0x86, 0xd0, 0x24, { 0x09, 0x00, 0x00, 0x00 } },
		{ "sdsr1", 0x82, 0, 0, { 0x01, 0x00, 0x00, 0x00 } },
		{ "iosr1", 0x7a, 0, 0, { 0x01, 0x00, 0x00, 0x00 } },
	};

	bool ok = true;
	for (unsigned i = 0; i < ARRAY_SIZE(switchers); i++) {
		uint8_t pmctrl = switchers[i].pmctrl, vout2 = switchers[i].vout2;
		if (vout2) {
			uint8_t v = 0xff;
			ok &= !bcmpmu_update(0, vout2, 0x3f, switchers[i].low_power);
			if (bcmpmu_read(0, vout2, &v) || (v & 0x3f) != switchers[i].low_power) {
				log_printf("pmu: %s low power voltage %02x, modes left alone\n",
					   switchers[i].name, v);
				continue;
			}
		}
		uint8_t m[4] = { 0xff, 0xff, 0xff, 0xff };
		for (unsigned j = 0; j < 4; j++)
			ok &= !bcmpmu_write(0, (uint8_t)(pmctrl + j), switchers[i].modes[j]);
		for (unsigned j = 0; j < 4; j++)
			ok &= !bcmpmu_read(0, (uint8_t)(pmctrl + j), &m[j]);
		log_printf("pmu: %s mode %02x %02x %02x %02x\n", switchers[i].name, m[0], m[1],
			   m[2], m[3]);
	}
	return ok;
}

static bool restore_trims(void)
{
	bool ok = true;
	if (trims_saved)
		for (unsigned i = 0; i < ARRAY_SIZE(charger_trims); i++)
			ok &= !bcmpmu_write(0, 0x51 + i, charger_trims[i]);
	return ok;
}

static void refresh_vbus(void)
{
	uint8_t env2 = 0, env4 = 0;
	bool ok2 = !bcmpmu_read(0, PMU_ENV2, &env2);
	bool ok4 = !bcmpmu_read(0, PMU_ENV4, &env4);
	if (!ok2 && !ok4)
		return;
	/* With OTG_SHUTDOWNB clear, the OTG comparator (ENV4[0]) can read 0
	 * while the charger detector (ENV2[0]/ENV2[7]) reports VBUS present. */
	bool present = (ok2 && (env2 & (ENV2_CHARGER | ENV2_USB_VALID))) ||
		       (ok4 && (env4 & ENV4_VBUS));
	if (present != vbus_cached) {
		vbus_cached = present;
		vbus_pending = true;
		trims_pending |= !present;
	}
}

static void refresh_key(void)
{
	uint8_t env;
	if (!bcmpmu_read(0, PMU_ENV5, &env))
		key_down = (env & ENV5_PONKEYB) != 0;
}

bool bcmpmu_init(void)
{
	static const struct {
		uint8_t map, reg, mask, val;
	} initdata[] = {
		/* Keep M0:0x14 bits 6:4 clear so STAT1/STAT2 stay routed to VBUS
		 * detection for both DWC2 and U-Boot fastboot after a warm reset. */
		{ 0, 0x14, 0xff, 0x85 }, { 0, 0x15, 0xff, 0x0e }, { 0, 0x1a, 0xff, 0xfe },
		{ 1, 0x00, 0xff, 0x23 }, { 1, 0x0d, 0xf0, 0x00 }, { 1, 0x0e, 0x3f, 0x00 },
		{ 1, 0x08, 0x01, 0x01 }, { 0, 0x16, 0x02, 0x02 }, { 1, 0x7b, 0xff, 0x0c },
		{ 1, 0x82, 0xff, 0x00 }, { 1, 0xef, 0xff, 0xff }, { 0, 0x08, 0xff, 0x24 },
		{ 0, 0x09, 0xff, 0xc2 }, { 0, 0x0a, 0xff, 0xc2 }, { 0, 0x0b, 0x37, 0x03 },
		{ 0, 0x0d, 0xff, 0 },    { 0, 0x0f, 0xff, 0x14 }, { 0, 0x44, 0x01, 0x01 },
		{ 1, 0x40, 0xff, 0xd8 }, { 1, 0x4e, 0x10, 0 },    { 0, 0x96, 0x40, 0x40 },
		{ 0, 0x9a, 0x40, 0x00 }, { 0, 0x9f, 0x40, 0x40 }, { 0, 0xc1, 0x3f, 0x00 },
		{ 0, 0xc4, 0x3f, 0x3e },
	};

	static const uint8_t unused[] = {
		PMU_REG_RF,   PMU_REG_SIM1, PMU_REG_SIM2, PMU_REG_SD,  PMU_REG_SDX, PMU_REG_MMC1,
		PMU_REG_MMC2, PMU_REG_GP2,  PMU_REG_LV1,  PMU_REG_LV2, PMU_REG_MIC, PMU_REG_IOSR2,
	};
	uint8_t id, revision, status;
	bus_ready = init_bus();
	/* The bootloader may have left a write in the PMU's FIFO. */
	fifo_pending = true;
	if (!bus_ready || bcmpmu_read(0, 0x1e, &id) || id != 0x54) {
		log_printf("pmu: no answer\n");
		return false;
	}
	pmu_found = true;
	/* Take over with charge and maintenance disabled, even if setup fails later. */
	bool ok = !bcmpmu_update(0, 0x42, 0x07, 0x04);
	if (!bcmpmu_read(0, 0x1f, &revision))
		log_printf("pmu: BCM590%02x rev %02x\n", id, revision);
	else
		ok = false;

	trims_saved = true;
	for (unsigned i = 0; i < ARRAY_SIZE(charger_trims); i++)
		trims_saved &= !bcmpmu_read(0, 0x51 + i, &charger_trims[i]);
	for (unsigned i = 0; i < PMU_INTS; i++)
		ok &= !bcmpmu_write(0, PMU_MASK_BASE + i, 0xff);
	for (unsigned i = 0; i < PMU_INTS; i++)
		ok &= !bcmpmu_read(0, PMU_INT_BASE + i, &status);
	for (unsigned i = 0; i < ARRAY_SIZE(initdata); i++)
		ok &= !bcmpmu_update(initdata[i].map, initdata[i].reg, initdata[i].mask,
				     initdata[i].val);
	ok &= set_switcher_modes();
	for (unsigned i = 0; i < ARRAY_SIZE(unused); i++)
		ok &= !regulator_disable(unused[i]);
	ok &= !regulator_enable(PMU_REG_CAM2, 0);
	log_rails();
	refresh_key();
	refresh_vbus();
	vbus_pending = false;
	if (!ok || !trims_saved)
		log_printf("pmu: setup incomplete (ok %u, trims %u)\n", (unsigned)ok,
			   (unsigned)trims_saved);
	return ok && trims_saved;
}

static void pmu_edge(unsigned pin)
{
	irq_ms = time_ms();
	irq_pending = true;
}

static void irq_setup(void)
{
	if (irq_configured)
		return;
	gpio_config(PMU_GPIO_IRQ, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	pad_write(PMUINT_PAD, pad_read(PMUINT_PAD) & ~0x708u);
	gpio_irq_config(PMU_GPIO_IRQ, GPIO_IRQ_EDGE_FALLING, pmu_edge);
	gpio_irq_enable(PMU_GPIO_IRQ);
	wake_pin_falling(PMU_GPIO_IRQ, true);
	irq_configured = true;
}

static bool irq_waiting(void)
{
	return irq_pending || (irq_configured && !gpio_get(PMU_GPIO_IRQ));
}

void bcmpmu_poll_irqs(void)
{
	if (!pmu_found)
		return;
	uint32_t flags = irq_save();
	bool pending = irq_waiting();
	uint32_t edge_ms = irq_pending ? irq_ms : time_ms();
	irq_pending = false;
	irq_restore(flags);
	/* The pin stays low until all pending status has been read. Bound
	 * the drain if it is stuck low or a register stops answering. */
	for (unsigned pass = 0; pending && pass < 4; pass++) {
		uint8_t ints[PMU_INTS] = { 0 };
		bool ok = true;
		for (unsigned i = 0; i < ARRAY_SIZE(ints); i++)
			ok &= !bcmpmu_read(0, PMU_INT_BASE + i, &ints[i]);
		if (ints[5] & PONKEY_EDGES) {
			key_pending = true;
			key_edge_ms = edge_ms;
			/* The latched edges also cover a press over before this pass. */
			key_down = !(ints[5] & BIT(1));
			refresh_key();
		}
		vbus_pending |= (ints[0] & VBUS_CABLE_EDGES) || (ints[3] & VBUS_VALID_EDGES);
		trims_pending |= (ints[0] & BIT(1)) != 0;
		/* Die over-temperature and low battery also prompt a battery poll. */
		if (charger_cb && (ints[0] || ints[1] || ints[2] || ints[3] || (ints[7] & BIT(6)) ||
				   (ints[9] & BIT(7))))
			charger_cb(ints[0], ints[1], ints[2], ints[3]);
		pending = ok && !gpio_get(PMU_GPIO_IRQ);
		edge_ms = time_ms();
	}
	refresh_vbus();
	if (trims_pending)
		trims_pending = !restore_trims();
}

bool power_key_is_down(void)
{
	return key_down;
}

const char *power_read_key_name(void)
{
	return NULL;
}

void power_key_irq_init(void)
{
	if (!pmu_found)
		return;
	irq_setup();
	if (bcmpmu_update(0, PMU_MASK_BASE + 5, PONKEY_EDGES | BIT(7), 0))
		log_printf("pmu: power key IRQ setup failed\n");
	refresh_key();
}

bool power_take_key_irq(uint32_t *edge_ms)
{
	if (irq_waiting())
		bcmpmu_poll_irqs();
	bool pending = key_pending;
	key_pending = false;
	if (pending)
		*edge_ms = key_edge_ms;
	return pending;
}

bool bcmpmu_is_vbus_present(void)
{
	return vbus_cached;
}

void bcmpmu_vbus_irq_init(void)
{
	if (!pmu_found)
		return;
	irq_setup();
	if (bcmpmu_update(0, PMU_MASK_BASE, VBUS_CABLE_EDGES, 0) ||
	    bcmpmu_update(0, PMU_MASK_BASE + 3, VBUS_VALID_EDGES, 0))
		log_printf("pmu: VBUS IRQ setup failed\n");
}

bool bcmpmu_take_vbus_irq(void)
{
	if (irq_waiting())
		bcmpmu_poll_irqs();
	bool pending = vbus_pending;
	vbus_pending = false;
	return pending;
}

bool vbus_is_present(void)
{
	return bcmpmu_is_vbus_present();
}

void vbus_irq_init(void)
{
	bcmpmu_vbus_irq_init();
}

bool vbus_take_irq(void)
{
	return bcmpmu_take_vbus_irq();
}

void bcmpmu_set_charger_cb(void (*fn)(uint8_t, uint8_t, uint8_t, uint8_t))
{
	charger_cb = fn;
}

static int adc_pair(uint8_t reg, uint16_t *raw)
{
	uint8_t msb, lsb;
	if (bcmpmu_read(1, reg, &msb) || (msb & BIT(2)) || bcmpmu_read(1, reg + 1, &lsb))
		return -EIO;
	*raw = ((msb & 3u) << 8) | lsb;
	return 0;
}

/* NTC uses the requested conversion, as the stock thermal monitor does.
 * INT9's RTM sources stay masked at the pin while they are polled here. */
static int adc_ntc(uint16_t *raw)
{
	const uint8_t int9 = PMU_INT_BASE + 8;
	uint8_t status, start_delay = 0;
	uint32_t start = time_ms();
	int ret = -EIO;
	for (unsigned attempt = 0; attempt < 3; attempt++) {
		if (bcmpmu_read(0, int9, &status) || bcmpmu_update(1, 0x21, 0x1f, start_delay) ||
		    bcmpmu_write(1, 0x20, (5u << 4) | 0x07))
			break;
		do {
			if (bcmpmu_read(0, int9, &status))
				goto finish;
			if (status & (BIT(2) | BIT(4))) {
				start_delay = 0x1f;
				break;
			}
			if (status & BIT(0)) {
				ret = adc_pair(0x3a, raw);
				break;
			}
			delay_us(250);
		} while (time_ms() - start < 1000);
		if (!ret || time_ms() - start >= 1000)
			break;
	}
finish:
	return bcmpmu_update(1, 0x20, BIT(2) | BIT(3), BIT(3)) ? -EIO : ret;
}

int bcmpmu_adc_read(uint8_t channel, uint16_t *raw)
{
	/* Map 1 SAR result register addresses from java_sony_bcmpmu_brooks_020.dtsi.
	 * Channels 2 and 11-13 do not have result registers; dietemp (14) sits at 0x38. */
	static const uint8_t regs[15] = {
		[0] = 0x22, [1] = 0x24, [3] = 0x28, [4] = 0x2a,  [5] = 0x2c,  [6] = 0x2e,
		[7] = 0x30, [8] = 0x32, [9] = 0x34, [10] = 0x36, [14] = 0x38,
	};
	if (!pmu_found || channel >= ARRAY_SIZE(regs) || !regs[channel] || !raw || in_irq())
		return -EINVAL;
	if (channel == 5)
		return adc_ntc(raw);
	for (unsigned attempt = 0; attempt < 3; attempt++) {
		if (!adc_pair(regs[channel], raw))
			return 0;
		delay_us(250);
	}
	return -EIO;
}

static bool rtc_snapshot(uint32_t *secs)
{
	static const uint8_t regs[] = { 0xe6, 0xe5, 0xe4, 0xe2, 0xe1, 0xe0 };
	uint8_t data[ARRAY_SIZE(regs)];
	for (unsigned i = 0; i < ARRAY_SIZE(regs); i++)
		if (bcmpmu_read(1, regs[i], &data[i]))
			return false;
	struct civil c = {
		.year = 2000u + data[0],
		.month = data[1] & 0x0f,
		.day = data[2] & 0x1f,
		.hour = data[3] & 0x1f,
		.minute = data[4] & 0x3f,
		.second = data[5] & 0x3f,
	};
	if (!c.day || !c.month || c.month > 12 || c.hour > 23 || c.minute > 59 || c.second > 59)
		return false;
	uint32_t epoch = epoch_from_civil(&c);
	struct civil check;
	civil_from_epoch(epoch, &check);
	if (check.year != c.year || check.month != c.month || check.day != c.day)
		return false;
	*secs = epoch;
	return true;
}

static bool rtc_sample(uint32_t *secs)
{
	uint32_t prev, next;
	if (!pmu_found || !rtc_snapshot(&prev))
		return false;
	for (unsigned attempt = 0; attempt < 3; attempt++) {
		if (!rtc_snapshot(&next))
			return false;
		if (prev == next) {
			*secs = next;
			return true;
		}
		prev = next;
	}
	return false;
}

uint32_t rtc_read(void)
{
	uint32_t secs;
	return rtc_sample(&secs) ? secs : 0;
}

bool rtc_is_valid(void)
{
	uint32_t secs;
	return rtc_sample(&secs);
}

void rtc_write(uint32_t secs)
{
	if (!pmu_found)
		return;
	struct civil c;
	civil_from_epoch(secs, &c);
	if (c.year < 2000)
		return;
	/* DOM is the validity marker. If a partial write fails, leave it clear. */
	if (bcmpmu_write(1, 0xe4, 0) || bcmpmu_write(1, 0xe6, c.year - 2000) ||
	    bcmpmu_write(1, 0xe5, c.month) || bcmpmu_write(1, 0xe3, c.weekday) ||
	    bcmpmu_write(1, 0xe2, c.hour) || bcmpmu_write(1, 0xe1, c.minute) ||
	    bcmpmu_write(1, 0xe0, c.second) || bcmpmu_write(1, 0xe4, c.day))
		log_printf("pmu: RTC write failed\n");
}

/* Off, the OTG block keeps its session valid and ID detection only, as
 * stock leaves it unless it is a host. Its VBUS comparator is off then,
 * which refresh_vbus allows for. */
void bcmpmu_otg_rest(bool rest)
{
	if (!pmu_found || rest == otg_resting || (rest && !otg_auto))
		return;
	uint8_t v = rest ? OTG_REST : OTG_ON;
	if (bcmpmu_write(1, OTGCTRL1, v)) {
		log_printf("pmu: otgctrl1 %02x not written\n", v);
		return;
	}
	otg_resting = rest;
	log_printf("pmu: otgctrl1 %02x\n", v);
}

void bcmpmu_otg_command(const char *args, say_fn say)
{
	if (!strcmp(args, "otg auto") || !strcmp(args, "otg on")) {
		otg_auto = !strcmp(args, "otg auto");
		if (!otg_auto)
			bcmpmu_otg_rest(false);
	} else if (strcmp(args, "otg")) {
		say("usage: usb otg [auto|on]\n");
		return;
	}
	uint8_t v = 0;
	int ret = bcmpmu_read(1, OTGCTRL1, &v);
	say("usb: otg %s, otgctrl1 %02x (%d)\n", otg_auto ? "off while unplugged" : "always on", v,
	    ret);
}

void bcmpmu_shutdown(void)
{
	if (!pmu_found)
		return;
	/* u-boot's fastboot waits for VBUS on the OTG comparator. */
	bcmpmu_otg_rest(false);
	/* Match Sony's exitdata: restore STAT1/STAT2 VBUS routing, disable
	 * thermal shutdown, and clear ACLD before a warm reset. */
	bcmpmu_update(0, 0x14, 0x70, 0x00);
	bcmpmu_update(0, 0x15, 0x01, 0x00);
	bcmpmu_update(1, 0x4e, 0x10, 0x00);
}

void bcmpmu_power_off(void)
{
	if (!pmu_found)
		return;
	uint8_t protect;
	if (!bcmpmu_read(0, 0x19, &protect) && !(protect & 3))
		bcmpmu_write(0, 0x18, 0x38);
	bcmpmu_update(0, 0x42, BIT(0) | BIT(1), 0);
	bcmpmu_update(0, 0x14, 0x70, 0);
	bcmpmu_update(0, 0x15, BIT(0), 0);
	bcmpmu_update(1, 0x4e, BIT(4), 0);
	restore_trims();
	if (bcmpmu_write(0, 0x01, BIT(2)))
		log_printf("pmu: power-off write failed\n");
}
