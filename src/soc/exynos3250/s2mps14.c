#include "asteroid.h"
#include "board/board.h"
#include "civil.h"
#include "idle_block.h"
#include "sched.h"
#include "s2mps14_rtc.h"
#include "soc/max77836.h"

#define BUS      0
#define BUS_HZ   400000
#define SDA      GPD1(0)
#define SCL      GPD1(1)
#define I2C_FUNC 2
#define ADDR     0x66
#define RTC_ADDR 0x06

#define IRQ_PIN GPX0(7)

#define REG_ID       0x00
#define REG_INT1     0x01
#define REG_INT1M    0x04
#define INT2_ALARM0  BIT(2)
#define REG_PWRONSRC 0x09 /* then what switched it off */
#define REG_RTC_BUF  0x0c
#define RTC_BUF_BT   BIT(2)
#define REG_B1CTRL1  0x19
#define REG_B2CTRL1  0x1b
#define REG_B2CTRL2  0x1c
#define REG_B3CTRL1  0x1d
#define REG_L1CTRL   0x23
#define LDO_N        25
#define LDO_EN_MASK  0xc0
#define LDO_EN_ON    0xc0
#define LDO_EN_PWREN 0x40
#define LDO_VSEL     0x3f

#define RTC_CTRL      0x00
#define RTC_UPDATE    0x02
#define RTC_SEC       0x04
#define RTC_ALARM0    0x0b
#define RTC_RUDR      BIT(0)
#define RTC_WUDR      BIT(4)
#define RTC_UPDATE_MS 50
#define RTC_REREAD_MS 60000

static bool ready;
static uint32_t errors;

static int rd(uint8_t addr, uint8_t reg, uint8_t *v, unsigned n)
{
	int ret = i2c_reg_read(BUS, addr, reg, v, n);
	errors += ret != 0;
	return ret;
}

static int wr(uint8_t addr, uint8_t reg, const uint8_t *v, unsigned n)
{
	uint8_t b[1 + S2MPS14_RTC_N];
	if (n > sizeof b - 1)
		return I2C_REFUSED;
	b[0] = reg;
	for (unsigned i = 0; i < n; i++)
		b[1 + i] = v[i];
	int ret = i2c_xfer(BUS, addr, b, n + 1, NULL, 0);
	errors += ret != 0;
	return ret;
}

static uint8_t chip(uint32_t addr)
{
	return addr >= 0x100 ? RTC_ADDR : ADDR;
}

uint8_t pmic_read(uint32_t addr)
{
	uint8_t v = 0;
	if (ready && addr <= PMIC_ADDR_MAX)
		rd(chip(addr), (uint8_t)addr, &v, 1);
	return v;
}

void pmic_write(uint32_t addr, uint8_t val)
{
	if (ready && addr <= PMIC_ADDR_MAX)
		wr(chip(addr), (uint8_t)addr, &val, 1);
}

static int update(uint8_t addr, uint8_t reg, uint8_t mask, uint8_t v)
{
	uint8_t old;
	int ret = rd(addr, reg, &old, 1);
	if (!ret) {
		old = (uint8_t)((old & ~mask) | v);
		ret = wr(addr, reg, &old, 1);
	}
	return ret;
}

static uint32_t ldo_step_uv(unsigned n, uint32_t *min_uv)
{
	switch (n) {
	case 1:
	case 2:
	case 5:
	case 6:
	case 9:
	case 10:
	case 22:
		*min_uv = 800000;
		return 12500;
	case 3:
	case 4:
	case 7:
	case 11:
	case 19:
	case 20:
	case 21:
	case 23:
		*min_uv = 800000;
		return 25000;
	default:
		*min_uv = 1800000;
		return 25000;
	}
}

/* The rails the watch runs from; LDO10 to LDO12 also follow a pin. */
static bool ldo_kept(unsigned n)
{
	return n <= 12 || n == 23;
}

static uint8_t on_mode(uint8_t reg);

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	if (regulator >= REGULATOR_MAX77836_LDO(1))
		return max77836_ldo(regulator - REGULATOR_MAX77836_LDO(0), true, voltage_uv);
	if (regulator == REGULATOR_S2MPS14_BT_32KHZ)
		return ready ? update(ADDR, REG_RTC_BUF, RTC_BUF_BT, RTC_BUF_BT) : -ENODEV;
	if (!ready || regulator < 1 || regulator > LDO_N || (regulator >= 10 && regulator <= 12))
		return -EINVAL;
	uint8_t mask = LDO_EN_MASK, val = on_mode((uint8_t)(REG_L1CTRL + regulator - 1));
	if (voltage_uv) {
		uint32_t min, step = ldo_step_uv(regulator, &min);
		if (voltage_uv < min || (voltage_uv - min) % step ||
		    (voltage_uv - min) / step > LDO_VSEL)
			return -EINVAL;
		mask |= LDO_VSEL;
		val |= (uint8_t)((voltage_uv - min) / step);
	}
	return update(ADDR, (uint8_t)(REG_L1CTRL + regulator - 1), mask, val);
}

int regulator_disable(uint32_t regulator)
{
	if (regulator >= REGULATOR_MAX77836_LDO(1))
		return max77836_ldo(regulator - REGULATOR_MAX77836_LDO(0), false, 0);
	if (regulator == REGULATOR_S2MPS14_BT_32KHZ)
		return ready ? update(ADDR, REG_RTC_BUF, RTC_BUF_BT, 0) : -ENODEV;
	if (!ready || regulator < 1 || regulator > LDO_N || ldo_kept(regulator))
		return -EINVAL;
	return update(ADDR, (uint8_t)(REG_L1CTRL + regulator - 1), LDO_EN_MASK, 0);
}

bool s2mps14_read_cpu_supply(uint8_t *sel)
{
	uint8_t v[2];
	if (!ready || rd(ADDR, REG_B2CTRL1, v, sizeof v) || !(v[0] & LDO_EN_MASK))
		return false;
	*sel = v[1];
	return true;
}

int s2mps14_set_cpu_supply(uint8_t sel)
{
	uint8_t got;
	if (!ready)
		return -ENODEV;
	int ret = wr(ADDR, REG_B2CTRL2, &sel, 1);
	if (!ret)
		ret = rd(ADDR, REG_B2CTRL2, &got, 1);
	return ret ? ret : got == sel ? 0 : -EIO;
}

static uint32_t rtc_secs, rtc_t, rtc_year;
static bool rtc_have, rtc_chip, rtc_set;

static bool rtc_fetch(void)
{
	uint8_t ctrl, r[S2MPS14_RTC_N];
	if (!ready || rd(RTC_ADDR, RTC_CTRL, &ctrl, 1) ||
	    update(RTC_ADDR, RTC_UPDATE, RTC_RUDR, RTC_RUDR))
		return false;
	delay_ms(1);
	uint32_t secs, year;
	if (rd(RTC_ADDR, RTC_SEC, r, sizeof r) || !s2mps14_rtc_decode(r, ctrl, &secs, &year))
		return false;
	rtc_secs = secs;
	rtc_year = year;
	rtc_t = time_ms();
	rtc_chip = ctrl & S2MPS14_RTC_CTRL_MODEL24;
	rtc_have = true;
	return true;
}

uint32_t rtc_read(void)
{
	if (ready && (!rtc_set || rtc_chip) && (!rtc_have || time_ms() - rtc_t >= RTC_REREAD_MS))
		rtc_fetch();
	return rtc_secs + (time_ms() - rtc_t) / 1000;
}

/* Never set, the chip starts over in 2013 in 12 hour mode. */
bool rtc_is_valid(void)
{
	if (rtc_set)
		return true;
	rtc_read();
	return rtc_have && rtc_chip && rtc_year > S2MPS14_RTC_UNSET_YEAR;
}

static int rtc_commit(uint8_t bits)
{
	int e = update(RTC_ADDR, RTC_UPDATE, bits, bits);
	uint32_t t0 = time_ms();
	uint8_t u = RTC_WUDR;
	while (!e && (u & RTC_WUDR) && time_ms() - t0 < RTC_UPDATE_MS)
		e = rd(RTC_ADDR, RTC_UPDATE, &u, 1);
	return e ? e : u & RTC_WUDR ? -ETIMEDOUT : 0;
}

static int rtc_store(uint32_t secs)
{
	uint8_t ctrl, r[S2MPS14_RTC_N];
	int e = rd(RTC_ADDR, RTC_CTRL, &ctrl, 1);
	if (!e && ctrl != S2MPS14_RTC_CTRL_MODEL24) {
		ctrl = S2MPS14_RTC_CTRL_MODEL24;
		e = wr(RTC_ADDR, RTC_CTRL, &ctrl, 1);
		if (!e)
			e = rtc_commit(RTC_WUDR | RTC_RUDR);
	}
	s2mps14_rtc_encode(secs, r);
	if (!e)
		e = wr(RTC_ADDR, RTC_SEC, r, sizeof r);
	return e ? e : rtc_commit(RTC_WUDR);
}

void rtc_write(uint32_t secs)
{
	struct civil c;
	civil_from_epoch(secs, &c);
	bool fits = c.year >= S2MPS14_RTC_BASE_YEAR && c.year < S2MPS14_RTC_BASE_YEAR + 100;
	int ret = ready && fits ? rtc_store(secs) : -EINVAL;
	if (ret)
		log_printf("rtc: not stored in the PMIC (%d), counting from the timer\n", ret);
	rtc_secs = secs;
	rtc_year = c.year;
	rtc_t = time_ms();
	rtc_have = rtc_set = true;
	rtc_chip = !ret;
}

bool rtc_refresh(uint32_t *secs)
{
	if (!rtc_fetch() || !rtc_chip)
		return false;
	*secs = rtc_secs;
	return true;
}

void rtc_advance(uint32_t elapsed_ms)
{
	rtc_t += elapsed_ms;
}

void rtc_catch_up(const struct sleep_clock *anchor)
{
	uint32_t now;
	if (!rtc_refresh(&now))
		return;
	uint32_t slept_ms = sleep_calc_catch_up(anchor, now, time_ms());
	timer_advance(slept_ms);
	rtc_advance(slept_ms);
}

/* The alarm only has to pull the PMIC's interrupt line down. */
static void alarm_irq(unsigned pin)
{
}

static bool alarm_line(void)
{
	static const uint8_t masks[3] = { 0xff, (uint8_t)~INT2_ALARM0, 0xff };
	uint8_t seen[3];
	static bool set_up;
	if (!set_up) {
		if (wr(ADDR, REG_INT1M, masks, sizeof masks))
			return false;
		gpio_config(IRQ_PIN, 0, GPIO_INPUT, GPIO_PULL_UP, 2);
		gpio_irq_config(IRQ_PIN, GPIO_IRQ_EDGE_FALLING, alarm_irq);
		gpio_irq_enable(IRQ_PIN);
		wake_pin_set(IRQ_PIN, WAKE_PIN_LOW);
		set_up = true;
	}
	return !rd(ADDR, REG_INT1, seen, sizeof seen) && gpio_get(IRQ_PIN);
}

/* Read first, as the chip takes the time back from its registers with the alarm's. */
bool s2mps14_set_alarm(uint32_t in_s, uint32_t *now)
{
	uint32_t rtc_now;
	uint8_t regs[S2MPS14_RTC_N], seen[3];
	if (!rtc_refresh(&rtc_now))
		return false;
	s2mps14_rtc_alarm(rtc_now + in_s, in_s != 0, regs);
	if (wr(RTC_ADDR, RTC_ALARM0, regs, sizeof regs) || rtc_commit(RTC_WUDR | RTC_RUDR))
		return false;
	if (!in_s)
		return !rd(ADDR, REG_INT1, seen, sizeof seen);
	*now = rtc_now;
	return alarm_line();
}

#define LDO(num) ((uint8_t)(REG_L1CTRL + (num) - 1))

static const uint8_t sleep_supplies[] = { REG_B1CTRL1, REG_B2CTRL1, REG_B3CTRL1, LDO(2),  LDO(4),
					  LDO(5),      LDO(6),      LDO(7),      LDO(8),  LDO(13),
					  LDO(14),     LDO(17),     LDO(18),     LDO(21), LDO(22) };

static bool ldo2_sleeps;

static bool sleeps(unsigned i)
{
	return sleep_supplies[i] != LDO(2) || ldo2_sleeps;
}

static uint8_t on_mode(uint8_t reg)
{
	for (unsigned i = 0; i < ARRAY_SIZE(sleep_supplies); i++)
		if (sleep_supplies[i] == reg && sleeps(i))
			return LDO_EN_PWREN;
	return LDO_EN_ON;
}

/* Standby only takes hold when PWREN drops, so the supplies can stay in it while awake. */
static void supplies_standby(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(sleep_supplies); i++) {
		uint8_t ctrl, reg = sleep_supplies[i];
		if (sleeps(i) && !rd(ADDR, reg, &ctrl, 1) && (ctrl & LDO_EN_MASK) == LDO_EN_ON)
			update(ADDR, reg, LDO_EN_MASK, LDO_EN_PWREN);
	}
}

static volatile bool key_edge;
static volatile uint32_t key_edge_t;

static void key_irq(unsigned n)
{
	key_edge_t = time_ms();
	key_edge = true;
	sched_irq();
}

bool power_key_is_down(void)
{
	return board->key_gpio[0] && !gpio_get(board->key_gpio[0]);
}

const char *power_read_key_name(void)
{
	return NULL;
}

void power_key_irq_init(void)
{
	unsigned pin = board->key_gpio[0];
	if (!pin)
		return;
	gpio_config(pin, 0, GPIO_INPUT, GPIO_PULL_UP, 2);
	gpio_irq_config(pin, GPIO_IRQ_EDGE_BOTH, key_irq);
	gpio_irq_enable(pin);
	wake_pin_set(pin, WAKE_PIN_LOW);
}

bool power_take_key_irq(uint32_t *edge_t)
{
	if (!key_edge)
		return false;
	key_edge = false;
	*edge_t = key_edge_t;
	return true;
}

bool s2mps14_init(unsigned rev)
{
	ldo2_sleeps = rev & 4;
	if (i2c_init(BUS, SDA, SCL, I2C_FUNC, BUS_HZ))
		return false;
	uint8_t id, src[2], clk = 0;
	if (rd(ADDR, REG_ID, &id, 1) || rd(ADDR, REG_PWRONSRC, src, 2)) {
		log_printf("pmic: no S2MPS14 (%lu errors)\n", errors);
		return false;
	}
	ready = true;
	supplies_standby();
	rd(ADDR, REG_RTC_BUF, &clk, 1);
	log_printf("pmic: S2MPS14 id %02x, on by %02x, off by %02x, 32 kHz %02x\n", id, src[0],
		   src[1], clk);
	if (rtc_fetch())
		log_printf("rtc: %lu, %s\n", rtc_secs,
			   rtc_chip && rtc_year > S2MPS14_RTC_UNSET_YEAR ? "set" : "never set");
	else
		log_printf("rtc: PMIC clock not read\n");
	return true;
}

bool s2mps14_is_present(void)
{
	return ready;
}
