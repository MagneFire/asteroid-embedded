/* Tetra's vibrator uses the AUDIOH DAC with VIBLDO as its supply. */
#include "asteroid.h"
#include "board/board.h"

#define HUB_POLICY0_MASK1 0x10
#define HUB_POLICY0_MASK2 0x48
#define CAPH_POLICY       BIT(23)
#define AUDIOH_POLICY     BIT(23)
#define CAPH_GATE         0x4b0
#define CAPH_DIV          (KHUB_CCU_BASE + 0xa34)
#define CAPH_78MHZ        0x31 /* ref_312m divided by four */
#define AUDIOH_GATE       0x4a0
#define AUDIOH_DIV        (KHUB_CCU_BASE + 0xa20)
#define AUDIOH_REF_26M    1
#define PERIPH_SEG_TRG    0xa40
#define CAPH_TRG          BIT(20)
#define AUDIOH_TRG        BIT(10)
#define CAPH_ENABLE       BIT(4)
#define CAPH_SW_GATE      BIT(5)
#define CAPH_RUNNING      BIT(20)
#define AUDIOH_ENABLE     (BIT(0) | BIT(4))
#define AUDIOH_SW_GATE    (BIT(1) | BIT(5))
#define AUDIOH_RUNNING    (BIT(16) | BIT(20))
#define KHUB_RST_PERIPH   0x08
#define RSTN_AUDIOH       BIT(15)

#define DAC_CTL        (AUDIOH_BASE + 0x00)
#define VIB_FIFO_CTRL  (AUDIOH_BASE + 0x2c)
#define VIB_CTRL       (AUDIOH_BASE + 0x140)
#define VIB_FIFO_DATA  (AUDIOH_BASE + 0x6000)
#define DAC_VIB_ENABLE BIT(5)
#define VIB_BYPASS     BIT(16)
#define VIB_POWER_DOWN BIT(0)
#define VIB_STRENGTH   0x7fbc

static bool running;

static void clocks_off(void)
{
	ccu_gate(KHUB_CCU_BASE, AUDIOH_GATE, AUDIOH_ENABLE, AUDIOH_RUNNING, false);
	ccu_gate(KHUB_CCU_BASE, CAPH_GATE, CAPH_ENABLE, CAPH_RUNNING, false);
}

static bool clocks_on(void)
{
	return ccu_gate(KHUB_CCU_BASE, CAPH_GATE, CAPH_ENABLE, CAPH_RUNNING, true) &&
	       ccu_gate(KHUB_CCU_BASE, AUDIOH_GATE, AUDIOH_ENABLE, AUDIOH_RUNNING, true);
}

static void drive_vibrator(bool on)
{
	writel((readl(VIB_FIFO_CTRL) & ~VIB_BYPASS) | (on ? VIB_BYPASS : 0), VIB_FIFO_CTRL);
	writel(0, VIB_FIFO_DATA);
	writel((readl(VIB_CTRL) & ~VIB_POWER_DOWN) | (on ? 0 : VIB_POWER_DOWN), VIB_CTRL);
	writel((readl(DAC_CTL) & ~DAC_VIB_ENABLE) | (on ? DAC_VIB_ENABLE : 0), DAC_CTL);
	if (on)
		writel(VIB_STRENGTH, VIB_FIFO_DATA);
	dsb();
}

static bool audioh_init(void)
{
	if (regulator_disable(PMU_REG_VIB) ||
	    !ccu_policy_mask(KHUB_CCU_BASE, HUB_POLICY0_MASK1, CAPH_POLICY, true) ||
	    !ccu_policy_mask(KHUB_CCU_BASE, HUB_POLICY0_MASK2, AUDIOH_POLICY, true))
		return false;

	ccu_unlock(KHUB_CCU_BASE);
	uint32_t caph_gate = KHUB_CCU_BASE + CAPH_GATE;
	uint32_t audioh_gate = KHUB_CCU_BASE + AUDIOH_GATE;
	writel(readl(caph_gate) | CAPH_SW_GATE, caph_gate);
	writel(readl(audioh_gate) | AUDIOH_SW_GATE, audioh_gate);
	ccu_lock(KHUB_CCU_BASE);

	/* Kona divider triggers require the peripheral clocks to be running first. */
	bool ok = clocks_on();
	if (ok) {
		ccu_unlock(KHUB_CCU_BASE);
		writel((readl(CAPH_DIV) & ~0x33u) | CAPH_78MHZ, CAPH_DIV);
		writel((readl(AUDIOH_DIV) & ~3u) | AUDIOH_REF_26M, AUDIOH_DIV);
		ccu_lock(KHUB_CCU_BASE);
		ccu_div_trigger(KHUB_CCU_BASE, PERIPH_SEG_TRG, CAPH_TRG);
		ccu_div_trigger(KHUB_CCU_BASE, PERIPH_SEG_TRG, AUDIOH_TRG);
		rst_assert(KHUB_RST_BASE, KHUB_RST_PERIPH, RSTN_AUDIOH, false);
		drive_vibrator(false);
	}
	clocks_off();
	return ok;
}

static void audioh_set(bool on)
{
	if (on == running)
		return;
	if (on) {
		if (!clocks_on() || regulator_enable(PMU_REG_VIB, 0)) {
			regulator_disable(PMU_REG_VIB);
			clocks_off();
			log_printf("haptics: AUDIOH could not start\n");
			return;
		}
		drive_vibrator(true);
	} else {
		drive_vibrator(false);
		if (regulator_disable(PMU_REG_VIB))
			log_printf("haptics: VIBLDO did not turn off\n");
		clocks_off();
	}
	running = on;
}

const struct motor_driver motor_audioh = { .init = audioh_init, .set = audioh_set };
