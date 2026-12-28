/* The line stays low until INT1 to INT3 are read, so every status read takes them. */
#include "asteroid.h"
#include "board/board.h"
#include "sched.h"
#include "soc/max77836.h"

#define BUS    (board->charger.i2c.bus)
#define BUS_HZ 100000
#define IRQ    (board->charger.irq)

#define INT1              0x01
#define INTMASK1          0x07
#define INTMASK2          0x08
#define INTMASK3          0x09
#define CONTROL1          0x0c
#define CONTROL2          0x0d
#define INT2_VBVOLT       BIT(4)
#define INT2_CHGTYP       BIT(0)
#define CONTROL1_SW_MASK  0x3f
#define CONTROL1_USB      0x09 /* COMN1SW and COMP2SW to the USB lines */
#define CONTROL2_LOWPWR   BIT(0)
#define CONTROL2_CPEN     BIT(2)
#define CHGTYP_DCP        3
#define CHGTYP_SPECIAL_1A 5

#define PMIC_ID      0x20
#define LDO_CNFG1(n) (0x51 + 2 * ((n) - 1))
#define LDO_PWRMD    0xc0
#define LDO_NORMAL   0xc0
#define LDO_TV       0x3f
#define LDO_MIN_UV   800000
#define LDO_STEP_UV  50000

static bool ready;
static volatile bool irq_seen;
/* An interrupt a status read took in before vbus_take_irq asked. */
static bool irq_told;
static uint8_t status2;
static bool status_known;
static uint32_t status_t, errors;

int max77836_read(uint8_t addr, uint8_t reg, uint8_t *v, unsigned n)
{
	int ret = i2c_reg_read(BUS, addr, reg, v, n);
	errors += ret != 0;
	return ret;
}

static int max77836_write(uint8_t addr, uint8_t reg, uint8_t value)
{
	int ret = i2c_reg_write(BUS, addr, reg, value);
	errors += ret != 0;
	return ret;
}

int max77836_update(uint8_t addr, uint8_t reg, uint8_t mask, uint8_t v)
{
	uint8_t old;
	int ret = max77836_read(addr, reg, &old, 1);
	if (!ret && (old & mask) != v)
		ret = max77836_write(addr, reg, (uint8_t)((old & ~mask) | v));
	return ret;
}

uint32_t max77836_get_errors(void)
{
	return errors;
}

int max77836_probe(uint8_t *id)
{
	const struct board_i2c *b = &board->charger.i2c;
	uint8_t pmic;
	*id = 0;
	if (i2c_init(b->bus, b->sda, b->scl, b->func, BUS_HZ))
		return -EIO;
	int ret = max77836_read(MAX77836_MUIC_ADDR, MAX77836_DEVICEID, id, 1);
	if (!ret)
		ret = max77836_read(MAX77836_PMIC_ADDR, PMIC_ID, &pmic, 1);
	if (!ret && (*id & 7) != MAX77836_VENDOR_MAXIM)
		ret = -ENODEV;
	return ret;
}

static void route_usb(void)
{
	int ret = max77836_update(MAX77836_MUIC_ADDR, CONTROL1, CONTROL1_SW_MASK, CONTROL1_USB);
	if (!ret)
		ret = max77836_update(MAX77836_MUIC_ADDR, CONTROL2, CONTROL2_LOWPWR | CONTROL2_CPEN,
				      CONTROL2_CPEN);
	if (ret)
		log_printf("muic: USB switches not set (%d)\n", ret);
}

static void ints_read(void)
{
	uint8_t v[3];
	max77836_read(MAX77836_MUIC_ADDR, INT1, v, sizeof v);
}

static uint8_t status2_read(uint32_t max_age_ms)
{
	if (!ready)
		return 0;
	if (!irq_seen && status_known && time_ms() - status_t < max_age_ms)
		return status2;
	uint32_t flags = irq_save();
	irq_told |= irq_seen;
	irq_seen = false;
	irq_restore(flags);
	ints_read();
	uint8_t v;
	if (!max77836_read(MAX77836_MUIC_ADDR, MAX77836_STATUS2, &v, 1)) {
		bool came = (v & MAX77836_STATUS2_VBVOLT) &&
			    !(status_known && (status2 & MAX77836_STATUS2_VBVOLT));
		if (status_known &&
		    (v ^ status2) & (MAX77836_STATUS2_VBVOLT | MAX77836_STATUS2_CHGTYP))
			log_printf("muic: status2 %02x -> %02x\n", status2, v);
		status2 = v;
		status_known = true;
		status_t = time_ms();
		if (came)
			route_usb();
	}
	return status2;
}

bool max77836_is_present(void)
{
	return ready;
}

bool max77836_init(void)
{
	uint8_t id;
	if (max77836_probe(&id))
		return false;
	ready = true;
	max77836_write(MAX77836_MUIC_ADDR, INTMASK1, 0);
	max77836_write(MAX77836_MUIC_ADDR, INTMASK2, INT2_VBVOLT | INT2_CHGTYP);
	max77836_write(MAX77836_MUIC_ADDR, INTMASK3, 0);
	ints_read();
	log_printf("muic: MAX77836 id %02x\n", id);
	status2_read(0);
	return true;
}

bool vbus_is_present(void)
{
	return !ready || !status_known || (status2_read(500) & MAX77836_STATUS2_VBVOLT);
}

bool max77836_is_on_usb(void)
{
	if (!ready || !status_known)
		return true;
	uint8_t s = status2_read(500), type = s & MAX77836_STATUS2_CHGTYP;
	return (s & MAX77836_STATUS2_VBVOLT) && (type < CHGTYP_DCP || type > CHGTYP_SPECIAL_1A);
}

static void muic_irq(unsigned n)
{
	irq_seen = true;
	sched_irq();
}

void vbus_irq_init(void)
{
	if (!ready || !IRQ)
		return;
	gpio_config(IRQ, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	gpio_irq_config(IRQ, GPIO_IRQ_EDGE_FALLING, muic_irq);
	gpio_irq_enable(IRQ);
	wake_pin_set(IRQ, WAKE_PIN_LOW);
	irq_seen = true;
}

bool vbus_take_irq(void)
{
	if (!irq_seen && !irq_told)
		return false;
	status2_read(0);
	irq_told = false;
	return true;
}

int max77836_ldo(unsigned n, bool on, uint32_t uv)
{
	if (!ready || n < 1 || n > 2)
		return -EINVAL;
	uint8_t mask = LDO_PWRMD, v = on ? LDO_NORMAL : 0;
	if (on && uv) {
		if (uv < LDO_MIN_UV || (uv - LDO_MIN_UV) % LDO_STEP_UV ||
		    (uv - LDO_MIN_UV) / LDO_STEP_UV > LDO_TV)
			return -EINVAL;
		mask |= LDO_TV;
		v |= (uint8_t)((uv - LDO_MIN_UV) / LDO_STEP_UV);
	}
	return max77836_update(MAX77836_PMIC_ADDR, (uint8_t)LDO_CNFG1(n), mask, v);
}
