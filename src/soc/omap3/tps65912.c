/* The TPS65912 power management chip on McSPI1: its supplies and the
 * power key. A register access is one 24-bit word, chip select high:
 * the write bit, the address, seven bits of nothing and the data. Its
 * interrupt line comes in on gpio 0, high while a status bit that is
 * not masked is set; the handler only masks the line, as SPI belongs
 * to the main loop, which reads the status and lets it through again.
 * The power key pulls the chip's GPIO3 low. */
#include "asteroid.h"

#define SPI_SYSCONFIG   (MCSPI1_BASE + 0x10)
#define SPI_SYSSTATUS   (MCSPI1_BASE + 0x14)
#define SPI_MODULCTRL   (MCSPI1_BASE + 0x28)
#define SPI_CHCONF      (MCSPI1_BASE + 0x2c)
#define SPI_CHSTAT      (MCSPI1_BASE + 0x30)
#define SPI_CHCTRL      (MCSPI1_BASE + 0x34)
#define SPI_TX          (MCSPI1_BASE + 0x38)
#define SPI_RX          (MCSPI1_BASE + 0x3c)
#define CHCONF_CLKD(n)  ((n) << 2) /* 48 MHz / 2^n */
#define CHCONF_WL(bits) (((bits) - 1) << 7)
#define CHCONF_DPE0     BIT(16) /* no transmission on the receive line */
#define CHCONF_FORCE    BIT(20)
#define CHSTAT_RXS      BIT(0)
#define CHSTAT_TXS      BIT(1)
/* 12 MHz, 24 bits, mode 0, chip select active high. */
#define CHCONF (CHCONF_CLKD(2) | CHCONF_WL(24) | CHCONF_DPE0)

#define DCDC1_OP    0x04
#define DCDC1_AVS   0x05
#define DCDC1_LIMIT 0x06
#define I2C_SPI_CFG 0x26
/* 0.5 V and 12.5 mV a step in the lowest range: 0.975 V, the vendor's
 * for 300 MHz. */
#define DCDC1_SEL_LOW 38
/* The supply moves 6.25 mV in a microsecond; twice the time for the
 * way up from the low voltage to the bootloader's. */
#define DCDC1_RAMP_US 100
#define LDO1_OP       0x10
#define LDO5          0x1c
#define INT_STS       0x39
#define INT_MSK       0x3a
#define INT_STS2      0x3b
#define INT_MSK2      0x3c
#define INT_MSK3      0x3e
#define INT_MSK4      0x40
#define GPIO3         0x43
#define VERNUM        0x64
#define REG_ENABLED   BIT(7)
#define OP_SELREG     BIT(6) /* the voltage is in the AVS register */
#define VSEL_MASK     0x3f
#define GPIO_STS      BIT(1)
#define INT2_GPIO3    (BIT(2) | BIT(3)) /* rising and falling */

#define GPIO_PMIC_IRQ 0

static bool ready, supply_scales;
static uint8_t supply_fast, bus_cfg;
static volatile bool key_irq;
static volatile uint32_t key_edge_ms;

static bool spi_wait(uint32_t bit)
{
	uint32_t t0 = time_us();
	while (!(readl(SPI_CHSTAT) & bit))
		if (time_us() - t0 > 10000)
			return false;
	return true;
}

static int spi_word(uint32_t tx, uint32_t *rx)
{
	uint32_t flags = irq_save();
	int ret = -1;
	writel(CHCONF | CHCONF_FORCE, SPI_CHCONF);
	writel(1, SPI_CHCTRL);
	if (spi_wait(CHSTAT_TXS)) {
		writel(tx, SPI_TX);
		if (spi_wait(CHSTAT_RXS)) {
			*rx = readl(SPI_RX);
			ret = 0;
		}
	}
	writel(0, SPI_CHCTRL);
	writel(CHCONF, SPI_CHCONF);
	irq_restore(flags);
	return ret;
}

uint8_t pmic_read(uint32_t addr)
{
	uint32_t rx = 0;
	if (!ready || spi_word((addr & 0xff) << 15, &rx))
		return 0;
	return (uint8_t)rx;
}

void pmic_write(uint32_t addr, uint8_t val)
{
	uint32_t rx;
	if (ready)
		spi_word(BIT(23) | (addr & 0xff) << 15 | val, &rx);
}

/* The 6-bit voltage code of an LDO: 25 mV steps from 0.8 V, 50 mV from
 * 1.6 V, 100 mV from 3.0 V. */
static uint8_t ldo_vsel(uint32_t uv)
{
	if (uv <= 1600000)
		return (uint8_t)(uv <= 800000 ? 0 : (uv - 800000) / 25000);
	if (uv <= 3000000)
		return (uint8_t)(32 + (uv - 1600000) / 50000);
	uint32_t sel = 60 + (uv - 3000000) / 100000;
	return (uint8_t)(sel > 63 ? 63 : sel);
}

/* LDO1 to 4 have three registers each, with the voltage in the one the
 * first names and the enable bit in the second; LDO5 to 10 have one. */
int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	if (!ready || regulator < 1 || regulator > 10)
		return -1;
	uint8_t sel = ldo_vsel(voltage_uv);
	if (regulator >= 5) {
		uint8_t reg = (uint8_t)(LDO5 + regulator - 5);
		pmic_write(reg, (pmic_read(reg) & ~(REG_ENABLED | VSEL_MASK)) | REG_ENABLED | sel);
		return pmic_read(reg) & REG_ENABLED ? 0 : -1;
	}
	uint8_t op_reg = (uint8_t)(LDO1_OP + (regulator - 1) * 3), avs = (uint8_t)(op_reg + 1);
	uint8_t vreg = pmic_read(op_reg) & OP_SELREG ? avs : op_reg;
	pmic_write(vreg, (pmic_read(vreg) & ~VSEL_MASK) | sel);
	pmic_write(avs, pmic_read(avs) | REG_ENABLED);
	return pmic_read(avs) & REG_ENABLED ? 0 : -1;
}

int regulator_disable(uint32_t regulator)
{
	if (!ready || regulator < 1 || regulator > 10)
		return -1;
	uint8_t reg = regulator >= 5 ? (uint8_t)(LDO5 + regulator - 5) :
				       (uint8_t)(LDO1_OP + (regulator - 1) * 3 + 1);
	pmic_write(reg, pmic_read(reg) & ~REG_ENABLED);
	return 0;
}

const char *power_key_name(void)
{
	return NULL;
}

bool power_key_is_down(void)
{
	return ready && !(pmic_read(GPIO3) & GPIO_STS);
}

static void pmic_irq(unsigned pin)
{
	gpio_irq_disable(GPIO_PMIC_IRQ);
	key_edge_ms = time_ms();
	key_irq = true;
}

void power_key_irq_init(void)
{
	if (!ready)
		return;
	pmic_write(INT_MSK, 0xff);
	pmic_write(INT_MSK2, (uint8_t)~INT2_GPIO3);
	pmic_write(INT_MSK3, 0xff);
	pmic_write(INT_MSK4, 0xff);
	pmic_write(INT_STS, pmic_read(INT_STS));
	pmic_write(INT_STS2, pmic_read(INT_STS2));
	gpio_config(GPIO_PMIC_IRQ, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	gpio_irq_config(GPIO_PMIC_IRQ, GPIO_IRQ_LEVEL_HIGH, pmic_irq);
	gpio_irq_enable(GPIO_PMIC_IRQ);
}

bool power_take_key_irq(uint32_t *edge_ms)
{
	if (!key_irq)
		return false;
	key_irq = false;
	*edge_ms = key_edge_ms;
	pmic_write(INT_STS, pmic_read(INT_STS));
	pmic_write(INT_STS2, pmic_read(INT_STS2));
	gpio_irq_enable(GPIO_PMIC_IRQ);
	return true;
}

/* What the vendor's driver writes when it starts, but for DCDC1, the
 * processor's supply. Its kernel moves that to another range and to the
 * SoC's voltage bus and sets a voltage for both right after; here it
 * stays in the bootloader's range and on this bus, where
 * cpu_supply_set_low sets it. */
/* clang-format off */
static const uint8_t setup[][2] = {
	{ 0x25, 0xd1 },	/* sleep allowed, interrupt line push-pull and active high */
	{ 0x26, 0x48 },	/* DCDC4 takes its voltage over the SoC's own bus; DCDC1 is set here */
	{ 0x29, 0x10 },	/* LDO5 goes off in sleep */
	{ 0x2a, 0x24 },	/* and so do DCDC1 and DCDC4 */
	{ 0x2d, 0x88 },	/* LDO4 and LDO8 discharge when off */
	{ 0x17, 0xc0 },	/* LDO3 in its low power mode */
	{ 0x19, 0x64 },	/* LDO4 switched by its second register, 1.8 V */
	{ 0x1a, 0x24 },	/* and off */
	{ 0x1b, 0x3f },
	{ 0x21, 0xf2 },	/* LDO10 in its low power mode */
	{ 0x62, 0x00 },	/* load switch off */
};
/* clang-format on */

/* The processor's supply at its low voltage, for the slow clock, or
 * back at the bootloader's, which it has reached on return. The clock
 * is slow already before the one and still slow after the other. */
void cpu_supply_set_low(bool low)
{
	if (!supply_scales)
		return;
	pmic_write(DCDC1_OP, low ? DCDC1_SEL_LOW : supply_fast);
	if (!low)
		delay_us(2 * DCDC1_RAMP_US);
	/* The first few are read back for the log. */
	static unsigned shown;
	if (shown < 4) {
		shown++;
		log_printf("pmic: dcdc1 set to %02x, reads %02x\n",
			   low ? DCDC1_SEL_LOW : supply_fast, pmic_read(DCDC1_OP));
	}
}

/* Before a reset, which leaves the chip as it is: the processor's supply
 * back at the bootloader's voltage and on the bus it left it on, as the
 * bootloader starts the CPU fast and sets its voltage over that bus. */
void cpu_supply_reset(void)
{
	if (!supply_scales)
		return;
	pmic_write(DCDC1_OP, supply_fast);
	delay_us(2 * DCDC1_RAMP_US);
	pmic_write(I2C_SPI_CFG, bus_cfg);
}

bool tps65912_init(void)
{
	clock_enable(CM_CORE, CORE_MCSPI1);
	writel(BIT(1), SPI_SYSCONFIG);
	for (unsigned i = 0; i < 100000 && !(readl(SPI_SYSSTATUS) & 1); i++)
		;
	/* Master, one channel, the chip select driven by hand. */
	writel(1, SPI_MODULCTRL);
	writel(CHCONF, SPI_CHCONF);
	ready = true;
	uint8_t ver = pmic_read(VERNUM), dcdc1 = pmic_read(DCDC1_AVS),
		limit = pmic_read(DCDC1_LIMIT);
	if (ver == 0xff && dcdc1 == 0xff) {
		log_printf("pmic: no answer (%02x)\n", ver);
		ready = false;
		return false;
	}
	uint8_t op = pmic_read(DCDC1_OP);
	bus_cfg = pmic_read(I2C_SPI_CFG);
	for (unsigned i = 0; i < ARRAY_SIZE(setup); i++)
		pmic_write(setup[i][0], setup[i][1]);
	/* Only a setting that is understood is touched: the lowest range,
	 * the voltage in this register, and higher than the low one. */
	supply_fast = op & 0x3f;
	supply_scales = !(limit >> 6) && !(op & 0xc0) && supply_fast > DCDC1_SEL_LOW &&
			pmic_read(DCDC1_OP) == op;
	log_printf("pmic: tps65912 version %02x, dcdc1 %02x/%02x in range %u%s, key %s\n", ver, op,
		   dcdc1, limit >> 6, supply_scales ? "" : ", left alone",
		   power_key_is_down() ? "down" : "up");
	return true;
}
