#include "asteroid.h"
#include "batt_therm.h"

#define CON1       (ADC_BASE + 0x00u)
#define CON2       (ADC_BASE + 0x04u)
#define DAT        (ADC_BASE + 0x0cu)
#define INT_EN     (ADC_BASE + 0x10u)
#define INT_STATUS (ADC_BASE + 0x14u)

#define CON1_START      BIT(0)
#define CON1_SOFT_RESET (2u << 1)
#define CON2_HIGHF      BIT(8)
#define CON2_ESEL       BIT(9)
#define CON2_OSEL       BIT(10)
#define DAT_MASK        0xfffu

#define PMU_ADC_PHY        (PMU_BASE + 0x718u)
#define CMU_SRC_FSYS       (CMU_BASE + 0xc240u)
#define CMU_SRC_MASK_FSYS  (CMU_BASE + 0xc340u)
#define CMU_DIV_FSYS0      (CMU_BASE + 0xc540u)
#define CMU_DIV_STAT_FSYS0 (CMU_BASE + 0xc640u)
#define CMU_GATE_SCLK_FSYS (CMU_BASE + 0xc840u)
#define GATE_SCLK_TSADC    BIT(9)
#define SRC_TSADC          28
#define SEL_XUSBXTI        1u
#define DIV_TSADC_MASK     0xff0fu
#define DIV_TSADC_6MHZ     3u
#define DIV_TSADC_STAT     0x101u

#define CHANNEL_BATTERY 0u
#define TIMEOUT_US      1000u

static void gates(bool on)
{
	uint32_t flags = irq_save();
	uint32_t ip = readl(CMU_GATE_IP_FSYS), sclk = readl(CMU_GATE_SCLK_FSYS);
	writel(on ? ip | GATE_TSADC : ip & ~GATE_TSADC, CMU_GATE_IP_FSYS);
	writel(on ? sclk | GATE_SCLK_TSADC : sclk & ~GATE_SCLK_TSADC, CMU_GATE_SCLK_FSYS);
	irq_restore(flags);
}

static bool wait(uint32_t reg, uint32_t mask, uint32_t want)
{
	uint32_t t0 = time_us();
	while ((readl(reg) & mask) != want)
		if (time_us() - t0 > TIMEOUT_US)
			return false;
	return true;
}

static bool sclk_setup(void)
{
	uint32_t flags = irq_save();
	writel((readl(CMU_SRC_FSYS) & ~(0xfu << SRC_TSADC)) | SEL_XUSBXTI << SRC_TSADC,
	       CMU_SRC_FSYS);
	writel(readl(CMU_SRC_MASK_FSYS) | BIT(SRC_TSADC), CMU_SRC_MASK_FSYS);
	writel((readl(CMU_DIV_FSYS0) & ~DIV_TSADC_MASK) | DIV_TSADC_6MHZ, CMU_DIV_FSYS0);
	irq_restore(flags);
	return wait(CMU_DIV_STAT_FSYS0, DIV_TSADC_STAT, 0);
}

/* A write straight after the reset is lost. */
static bool con2_set(uint32_t v)
{
	uint32_t t0 = time_us();
	do {
		writel(v, CON2);
		if (readl(CON2) == v)
			return true;
	} while (time_us() - t0 <= TIMEOUT_US);
	return false;
}

static bool adc_read(unsigned channel, uint32_t *adc)
{
	uint16_t v[BATT_THERM_SAMPLES];
	uint32_t con2 = CON2_OSEL | CON2_ESEL | CON2_HIGHF | channel;
	gates(true);
	bool ok = sclk_setup();
	writel(1, PMU_ADC_PHY);
	writel(CON1_SOFT_RESET, CON1);
	ok = ok && con2_set(con2);
	writel(1, INT_STATUS);
	writel(1, INT_EN);
	/* The first result after power-up is not used. */
	for (unsigned i = 0; ok && i <= BATT_THERM_SAMPLES; i++) {
		writel(readl(CON1) | CON1_START, CON1);
		ok = wait(INT_STATUS, 1, 1);
		if (i)
			v[i - 1] = readl(DAT) & DAT_MASK;
		writel(1, INT_STATUS);
	}
	ok = ok && readl(CON2) == con2;
	writel(0, INT_EN);
	writel(readl(CON1) & ~CON1_START, CON1);
	writel(0, CON2);
	writel(0, PMU_ADC_PHY);
	gates(false);
	if (ok)
		*adc = batt_therm_mean(v);
	return ok;
}

bool pmic_battery_temp(int *t)
{
	uint32_t adc;
	if (!adc_read(CHANNEL_BATTERY, &adc))
		return false;
	*t = batt_therm_decidegrees(adc);
	return true;
}
