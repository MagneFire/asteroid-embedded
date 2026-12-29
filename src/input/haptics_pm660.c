/* PM660 haptics block with an ERM motor, peripheral 0xc0 on SPMI slave 1,
 * set up as the vendor's qti-haptics does: driven at VMAX for as long as
 * PLAY is set, with the brake and the LRA's auto-resonance off. The block
 * itself goes off a play period and 1 ms after PLAY. Its state survives a
 * warm reset, so init stops it first. */
#include "asteroid.h"
#include "board/board.h"
#include "sched.h"

#define HAP_BASE          0x01c000
#define HAP_TYPE          (HAP_BASE + 0x04)
#define HAP_SUBTYPE       (HAP_BASE + 0x05)
#define HAP_STATUS1       (HAP_BASE + 0x0a)
#define HAP_EN_CTL1       (HAP_BASE + 0x46)
#define HAP_EN_CTL2       (HAP_BASE + 0x48)
#define HAP_EN_CTL3       (HAP_BASE + 0x4a)
#define HAP_AUTO_RES_CTRL (HAP_BASE + 0x4b)
#define HAP_CFG1          (HAP_BASE + 0x4c)
#define HAP_SEL           (HAP_BASE + 0x4e)
#define HAP_VMAX_CFG      (HAP_BASE + 0x51)
#define HAP_ILIM_CFG      (HAP_BASE + 0x52)
#define HAP_RATE_CFG1     (HAP_BASE + 0x54)
#define HAP_SC_CLR        (HAP_BASE + 0x59)
#define HAP_ZX_CFG        (HAP_BASE + 0x5a)
#define HAP_PLAY          (HAP_BASE + 0x70)

#define STATUS1_SHORT     BIT(3)
#define EN_CTL1_ENABLE    BIT(7)
#define EN_CTL2_BRAKE     BIT(0)
#define EN_CTL3_DRIVE     0xfd /* all but the zero-crossing hysteresis */
#define AUTO_RES_ENABLE   BIT(7)
#define CFG1_ERM          1
#define SEL_SOURCE        (BIT(5) | BIT(4) | BIT(0)) /* 0: VMAX, started by PLAY */
#define VMAX_LEVEL        0x3e
#define VMAX_LEVEL_SHIFT  1
#define VMAX_STEP_MV      116
#define VMAX_MAX_MV       3596
#define ILIM_1000MA       BIT(1)
#define SC_CLEAR          BIT(0)
#define ZX_DEBOUNCE       0x07
#define ZX_DEBOUNCE_80US  3
#define PLAY_START        BIT(7)
#define PLAY_RATE_US      10000
#define PLAY_RATE_STEP_US 5
#define DISABLE_MS        (PLAY_RATE_US / 1000 + 1)
#define SHORTS_MAX        5

static unsigned shorts;

static uint8_t level_of(uint16_t voltage_mv)
{
	return (uint8_t)((voltage_mv < VMAX_MAX_MV ? voltage_mv : VMAX_MAX_MV) / VMAX_STEP_MV);
}

static bool write_reg(uint32_t reg, uint8_t value)
{
	return !spmi_write(reg, &value, 1);
}

static bool update_reg(uint32_t reg, uint8_t mask, uint8_t value)
{
	uint8_t old;
	return !spmi_read(reg, &old, 1) && write_reg(reg, (uint8_t)((old & ~mask) | value));
}

static bool set_level(uint8_t level)
{
	return update_reg(HAP_VMAX_CFG, VMAX_LEVEL, (uint8_t)(level << VMAX_LEVEL_SHIFT));
}

static bool disable_run(uint32_t now)
{
	write_reg(HAP_EN_CTL1, 0);
	return false;
}

static struct sched_task disable_task = { .name = "haptics off", .run = disable_run };

static bool pm660_haptics_init(void)
{
	static const uint8_t rate[2] = {
		(PLAY_RATE_US / PLAY_RATE_STEP_US) & 0xff,
		(PLAY_RATE_US / PLAY_RATE_STEP_US) >> 8,
	};
	if (!pmic_is_pm660())
		return false;
	uint8_t level = level_of(board->motor_pins.vib_mv);
	bool is_set = write_reg(HAP_PLAY, 0) && write_reg(HAP_EN_CTL1, 0) &&
		      write_reg(HAP_CFG1, CFG1_ERM) && write_reg(HAP_ILIM_CFG, ILIM_1000MA) &&
		      write_reg(HAP_EN_CTL3, EN_CTL3_DRIVE) &&
		      update_reg(HAP_ZX_CFG, ZX_DEBOUNCE, ZX_DEBOUNCE_80US) &&
		      !spmi_write(HAP_RATE_CFG1, rate, sizeof rate) &&
		      update_reg(HAP_AUTO_RES_CTRL, AUTO_RES_ENABLE, 0) &&
		      update_reg(HAP_EN_CTL2, EN_CTL2_BRAKE, 0) &&
		      update_reg(HAP_SEL, SEL_SOURCE, 0) && set_level(level);
	uint8_t vmax = pmic_read(HAP_VMAX_CFG), config = pmic_read(HAP_CFG1);
	log_printf("haptics: pm660 type %02x.%02x cfg %02x vmax %02x, %u mV%s\n",
		   pmic_read(HAP_TYPE), pmic_read(HAP_SUBTYPE), config, vmax, level * VMAX_STEP_MV,
		   is_set ? "" : ", not taken");
	return is_set && config == CFG1_ERM && (vmax & VMAX_LEVEL) == level << VMAX_LEVEL_SHIFT &&
	       sched_add(&disable_task);
}

/* The vendor's limit is as many shorts within a second of each other. */
static void check_short(void)
{
	uint8_t status;
	if (spmi_read(HAP_STATUS1, &status, 1))
		return;
	if (!(status & STATUS1_SHORT)) {
		shorts = 0;
		return;
	}
	write_reg(HAP_SC_CLR, SC_CLEAR);
	if (++shorts > SHORTS_MAX)
		log_printf("haptics: motor shorted, left off\n");
}

static void pm660_haptics_set(bool enable)
{
	if (enable) {
		if (shorts > SHORTS_MAX)
			return;
		sched_cancel(&disable_task);
		write_reg(HAP_EN_CTL1, EN_CTL1_ENABLE);
		write_reg(HAP_PLAY, PLAY_START);
		return;
	}
	write_reg(HAP_PLAY, 0);
	if (shorts <= SHORTS_MAX)
		check_short();
	sched_after(&disable_task, time_ms(), DISABLE_MS);
}

static void pm660_haptics_light(bool is_tick)
{
	uint16_t tick_mv = board->motor_pins.tick_mv;
	if (tick_mv)
		set_level(level_of(is_tick ? tick_mv : board->motor_pins.vib_mv));
}

const struct motor_driver motor_pm660_erm = {
	.init = pm660_haptics_init,
	.set = pm660_haptics_set,
	.light = pm660_haptics_light,
};
