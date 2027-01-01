/* PM8226, PM8916 or PM660 on SPMI slave 0. The PON block (peripheral
 * 0x08) records why the chip powered on and decides what a PS_HOLD drop
 * does: configured here as a warm reset so DRAM, and with it the
 * persistent log, survives every reboot the firmware or the watchdog
 * causes, except a deliberate one on the SDA429W and the PMIC's own
 * watchdog. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "sched.h"
#include "storage/emmc.h"
#include "storage/storage.h"
#include "log.h"

/* VADC channels (the block itself is below). */
#define CHAN_USBIN      0
#define CHAN_VBAT_SNS   6
#define CHAN_VPH_PWR    7
#define CHAN_REF_625MV  9
#define CHAN_REF_1250MV 10

#define REVID_TYPE             0x000104
#define REVID_SUBTYPE          0x000105
#define REVID_TYPE_PMIC        0x51
#define REVID_SUBTYPE_PM8226   0x04
#define REVID_SUBTYPE_PM8916   0x0b
#define REVID_SUBTYPE_PM660    0x1b
#define PON_PERPH_SUBTYPE      0x000805
#define PON_GEN2_PRIMARY       0x04
#define PON_REASON1            0x000808
#define PON_WARM_RESET_REASON1 0x00080a
#define PON_WARM_RESET_REASON2 0x00080b
#define PON_POFF_REASON1       0x00080c
#define PON_POFF_REASON2       0x00080d
#define PON_PS_HOLD_RESET_CTL  0x00085a
#define PON_PS_HOLD_RESET_CTL2 0x00085b
#define PON_PULL_CTL           0x000870
#define PULL_RESIN_KPDPWR      0x03
#define PON_KPDPWR_S1_TIMER    0x000840
#define PON_KPDPWR_S2_TIMER    0x000841
#define PON_KPDPWR_S2_CNTL     0x000842
#define PON_KPDPWR_S2_CNTL2    0x000843
#define PON_WD_S1_TIMER        0x000854 /* seconds */
#define PON_WD_S2_TIMER        0x000855
#define PON_WD_S2_CNTL         0x000856
#define PON_WD_S2_CNTL2        0x000857
#define PON_WD_PET             0x000858
#define RESET_TYPE_HARD        0x7
#define RESET_TYPE_WARM        0x1
#define RESET_TYPE_SHUTDOWN    0x4
#define S2_RESET_EN            BIT(7)
/* 10 sleep clock cycles with the reset off before its type changes, with
 * qpnp-power-on's 50% margin for the internal clock. */
#define PS_HOLD_WAIT_US 500
#define SMPS2_MODE      0x011745
#define SMPS_MODE_AUTO  0x40

static char reason[256];

/* PON_REASON1 bits, then the bits shared by the warm reset and power-off
 * reason registers (first byte, second byte), as qpnp-power-on names them. */
static const char *const pon_names[8] = { "hard-reset", "smpl", "rtc", "dc",
					  "usb",        "pon1", "cbl", "kpd" };
static const char *const off_names1[8] = { "soft", "ps-hold",   "pmic-wd", "gp1",
					   "gp2",  "kpd+resin", "resin",   "kpd" };
static const char *const off_names2[8] = { 0, 0, 0, "charger", "tft", "uvlo", "otst3", "stage3" };

/* The PM660's second generation PON block keeps them elsewhere, with the
 * faults and the stage 3 reset apart from the power-off reasons. */
#define PON_GEN2_REASON1            0x0008c0
#define PON_GEN2_WARM_RESET_REASON1 0x0008c2
#define PON_GEN2_POFF_REASON1       0x0008c5
#define PON_GEN2_OFF_REASON         0x0008c7
#define PON_GEN2_FAULT_REASON1      0x0008c8
#define PON_GEN2_FAULT_REASON2      0x0008c9
#define PON_GEN2_S3_RESET_REASON    0x0008ca
static const char *const fault_names1[8] = { "gp-fault0", "gp-fault1", "gp-fault2", "gp-fault3",
					     "mbg",       "ovlo",      "uvlo",      "avdd-rb" };
static const char *const fault_names2[8] = {
	0, 0, 0, "fault-n", "pbs-wd", "pbs-nack", "restart-pon", "otst3"
};
static const char *const s3_names[8] = { 0, 0, 0, 0, "fault-n", "pbs-wd", "pbs-nack", "kpd/resin" };

static enum pmic_model model;

bool pmic_is_pm660(void)
{
	return model == PMIC_PM660;
}

bool pmic_is_known(void)
{
	return model != PMIC_UNKNOWN;
}

static void names(char *s, size_t cap, uint8_t bits, const char *const *table)
{
	size_t n = strlen(s);
	for (unsigned i = 0; i < 8; i++)
		if ((bits & 1u << i) && table[i] && n < cap)
			n += (size_t)snprintf(s + n, cap - n, " %s", table[i]);
}

/* The power key's hold before a reset, at the S1 timer's steps, and
 * 10 ms more on the S2 timer, as the vendor trees set it. */
static void key_reset(uint16_t ms)
{
	static const uint16_t s1_ms[16] = { 0,   32,  56,   80,   138,  184,  272,  408,
					    608, 904, 1352, 2048, 3072, 4480, 6720, 10256 };
	unsigned i = 15;
	while (i && s1_ms[i] > ms)
		i--;
	pmic_write(PON_KPDPWR_S2_CNTL2, 0);
	delay_us(300);
	pmic_write(PON_KPDPWR_S1_TIMER, (uint8_t)i);
	pmic_write(PON_KPDPWR_S2_TIMER, 1);
	pmic_write(PON_KPDPWR_S2_CNTL, RESET_TYPE_HARD);
	pmic_write(PON_KPDPWR_S2_CNTL2, S2_RESET_EN);
	snprintf(reason + strlen(reason), sizeof reason - strlen(reason), ", key reset %u ms",
		 s1_ms[i]);
}

/* Stopped by pmic_init. Unlike a bite of the SoC's own watchdog, its reset
 * does not need the secure world. */
int pmic_arm_watchdog(uint8_t seconds)
{
	const struct {
		uint32_t reg;
		uint8_t value;
	} writes[] = {
		{ PON_WD_S2_CNTL2, 0 },           { PON_WD_S1_TIMER, seconds },
		{ PON_WD_S2_TIMER, 1 },           { PON_WD_S2_CNTL, RESET_TYPE_HARD },
		{ PON_WD_S2_CNTL2, S2_RESET_EN }, { PON_WD_PET, 1 },
	};

	for (unsigned i = 0; i < ARRAY_SIZE(writes); i++) {
		int ret = spmi_write(writes[i].reg, &writes[i].value, 1);
		if (ret)
			return ret;
		if (!i)
			delay_us(PS_HOLD_WAIT_US);
	}
	return 0;
}

static void reasons_gen1(void)
{
	uint8_t pon = pmic_read(PON_REASON1);
	uint8_t warm1 = pmic_read(PON_WARM_RESET_REASON1),
		warm2 = pmic_read(PON_WARM_RESET_REASON2);
	uint8_t poff1 = pmic_read(PON_POFF_REASON1), poff2 = pmic_read(PON_POFF_REASON2);
	snprintf(reason + strlen(reason), sizeof reason - strlen(reason), " pon %02x", pon);
	names(reason, sizeof reason, pon, pon_names);
	snprintf(reason + strlen(reason), sizeof reason - strlen(reason), " warm %02x%02x", warm1,
		 warm2);
	names(reason, sizeof reason, warm1, off_names1);
	names(reason, sizeof reason, warm2, off_names2);
	snprintf(reason + strlen(reason), sizeof reason - strlen(reason), " poff %02x%02x", poff1,
		 poff2);
	names(reason, sizeof reason, poff1, off_names1);
	names(reason, sizeof reason, poff2, off_names2);
}

static void reasons_gen2(void)
{
	uint8_t pon = pmic_read(PON_GEN2_REASON1), warm = pmic_read(PON_GEN2_WARM_RESET_REASON1);
	uint8_t off = pmic_read(PON_GEN2_OFF_REASON), poff = pmic_read(PON_GEN2_POFF_REASON1);
	uint8_t fault1 = pmic_read(PON_GEN2_FAULT_REASON1),
		fault2 = pmic_read(PON_GEN2_FAULT_REASON2),
		s3 = pmic_read(PON_GEN2_S3_RESET_REASON);
	snprintf(reason + strlen(reason), sizeof reason - strlen(reason), " pon %02x", pon);
	names(reason, sizeof reason, pon, pon_names);
	snprintf(reason + strlen(reason), sizeof reason - strlen(reason), " warm %02x", warm);
	names(reason, sizeof reason, warm, off_names1);
	snprintf(reason + strlen(reason), sizeof reason - strlen(reason), " off %02x poff %02x",
		 off, poff);
	names(reason, sizeof reason, poff, off_names1);
	snprintf(reason + strlen(reason), sizeof reason - strlen(reason), " fault %02x%02x", fault1,
		 fault2);
	names(reason, sizeof reason, fault1, fault_names1);
	names(reason, sizeof reason, fault2, fault_names2);
	snprintf(reason + strlen(reason), sizeof reason - strlen(reason), " s3 %02x", s3);
	names(reason, sizeof reason, s3, s3_names);
}

static void set_ps_hold_reset(uint8_t type)
{
	pmic_write(PON_PS_HOLD_RESET_CTL2, 0);
	delay_us(PS_HOLD_WAIT_US);
	pmic_write(PON_PS_HOLD_RESET_CTL, type);
	pmic_write(PON_PS_HOLD_RESET_CTL2, S2_RESET_EN);
}

void pmic_init(void)
{
	uint8_t type = 0, sub = 0;
	int err = spmi_read(REVID_TYPE, &type, 1);
	if (!err)
		err = spmi_read(REVID_SUBTYPE, &sub, 1);
	if (!err && type == REVID_TYPE_PMIC)
		model = sub == REVID_SUBTYPE_PM8226 ? PMIC_PM8226 :
			sub == REVID_SUBTYPE_PM8916 ? PMIC_PM8916 :
			sub == REVID_SUBTYPE_PM660  ? PMIC_PM660 :
						      PMIC_UNKNOWN;
	/* Its regulators are numbered and sized per model: L8 is 2.9 V on
	 * a PM8916 and 1.8 V on a PM660. */
	if (!model)
		log_printf("pmic: type %02x.%02x not known (error %d), no rail votes, ADC or "
			   "cluster collapse\n",
			   type, sub, err);
	snprintf(reason, sizeof reason, "pmic type %02x.%02x", type, sub);
	if (pmic_read(PON_PERPH_SUBTYPE) == PON_GEN2_PRIMARY)
		reasons_gen2();
	else
		reasons_gen1();

	uint8_t off = 0;
	int ret = spmi_write(PON_WD_S2_CNTL2, &off, 1);
	if (ret)
		log_printf("pmic: watchdog not stopped (%d)\n", ret);
	set_ps_hold_reset(RESET_TYPE_WARM);
	snprintf(reason + strlen(reason), sizeof reason - strlen(reason), " ps_hold %02x/%02x",
		 pmic_read(PON_PS_HOLD_RESET_CTL), pmic_read(PON_PS_HOLD_RESET_CTL2));

	if (chip == &chip_8026 && model == PMIC_PM8226)
		pmic_write(SMPS2_MODE, SMPS_MODE_AUTO);
	if (board->key_reset_ms)
		key_reset(board->key_reset_ms);
	/* A RESIN key read without its pull-up could read as held. */
	if (board->resin_key) {
		uint8_t pull = pmic_read(PON_PULL_CTL);
		if ((pull & PULL_RESIN_KPDPWR) != PULL_RESIN_KPDPWR) {
			pmic_write(PON_PULL_CTL, pull | PULL_RESIN_KPDPWR);
			log_printf("pmic: key pull-ups were %02x\n", pull);
		}
	}

	/* The system rail and the battery sense pin, both divided by three,
	 * and USB in, divided by twenty: on smelt the sense pin follows the
	 * rail, which USB holds near 5 V, and the cell only takes over once
	 * the rail is below it. */
	int c625 = pmic_measure_vadc_raw(CHAN_REF_625MV, 0),
	    c1250 = pmic_measure_vadc_raw(CHAN_REF_1250MV, 0);
	if (c625 >= 0 && c1250 > c625) {
		int32_t vph = pmic_measure_vadc_raw(CHAN_VPH_PWR, 2),
			vbat = pmic_measure_vadc_raw(CHAN_VBAT_SNS, 2),
			usb = pmic_measure_vadc_raw(CHAN_USBIN, 2);
#define MV(raw, div) (((625 + (int32_t)((raw) - c625) * 625 / (c1250 - c625))) * (div))
		if (vph >= 0 && vbat >= 0 && usb >= 0)
			snprintf(reason + strlen(reason), sizeof reason - strlen(reason),
				 ", vph %ld mV, vbat_sns %ld mV, usb %ld mV", (long)MV(vph, 3),
				 (long)MV(vbat, 3), (long)MV(usb, 20));
#undef MV
	}
}

const char *boot_get_reason(void)
{
	return reason;
}

void boot_reason_add(const char *s)
{
	size_t n = strlen(reason);
	snprintf(reason + n, sizeof reason - n, "%s", s);
}

static bool power_off_armed;

/* Makes the next PS_HOLD drop power the watch off instead of resetting
 * it; the power key, or a charger, turns it back on. */
void power_off_arm(void)
{
	power_off_armed = true;
	set_ps_hold_reset(RESET_TYPE_SHUTDOWN);
}

void pmic_arm_hard_reset(void)
{
	set_ps_hold_reset(RESET_TYPE_HARD);
}

bool pmic_is_power_off_armed(void)
{
	return power_off_armed;
}

/* Power key: the PON block's real-time status, bit 0 = KPDPWR_N low,
 * bit 1 = RESIN_N low. */
#define PON_INT_RT_STS 0x000810
#define PON_KPDPWR     BIT(0)
#define PON_RESIN      BIT(1)
#define PON_KEYS       (PON_KPDPWR | (board->resin_key ? PON_RESIN : 0))

bool power_key_is_down(void)
{
	if (pmic_read(PON_INT_RT_STS) & PON_KEYS)
		return true;
	for (unsigned i = 0; i < ARRAY_SIZE(board->keys); i++)
		if (board->keys[i].gpio && !gpio_get(board->keys[i].gpio))
			return true;
	return false;
}

/* The key also raises a PMIC interrupt on both edges, which reaches the
 * MPM and so wakes the watch from its deepest sleep. The interrupt
 * handler only masks it at the arbiter: SPMI transfers belong to the main
 * loop, which acknowledges the press and unmasks it again. */
#define PON_INT_SET_TYPE      0x000811
#define PON_INT_POLARITY_HIGH 0x000812
#define PON_INT_POLARITY_LOW  0x000813
#define PON_INT_LATCHED_CLR   0x000814
#define PON_INT_EN_SET        0x000815

static int pon_apid = -1, usb_apid = -1;
static volatile bool key_irq, usb_irq;
/* The gpio of the last key edge, 0 when the PMIC raised it. */
static volatile unsigned key_gpio;
static volatile uint32_t key_edge_t;

/* The power key and the USB path share the PMIC's interrupt line; each
 * is masked until the main loop has handled it. One that comes with
 * neither status bit set masks both. */
static void spmi_periph_irq(void)
{
	bool key = pon_apid >= 0 && spmi_read_irq_status(pon_apid),
	     usb = usb_apid >= 0 && spmi_read_irq_status(usb_apid);
	sched_irq();
	if (key || !usb) {
		if (pon_apid >= 0)
			spmi_irq_disable(pon_apid);
		key_gpio = 0;
		key_edge_t = time_ms();
		key_irq = true;
	}
	if (usb || !key) {
		if (usb_apid >= 0)
			spmi_irq_disable(usb_apid);
		usb_irq = usb_apid >= 0;
	}
}

static void key_edge(unsigned n)
{
	gpio_irq_ack(n);
	key_gpio = n;
	key_edge_t = time_ms();
	key_irq = true;
}

/* A short press can be over before this runs, so without a key held the
 * last interrupt tells. */
const char *power_read_key_name(void)
{
	static char name[12];
	if (!board->keys[0].gpio && !board->resin_key)
		return NULL;
	uint8_t sts = pmic_read(PON_INT_RT_STS);
	if (sts & PON_KPDPWR)
		return "power key";
	if (sts & PON_KEYS & PON_RESIN)
		return "resin";
	unsigned gpio = key_gpio;
	for (unsigned i = 0; i < ARRAY_SIZE(board->keys); i++)
		if (board->keys[i].gpio && !gpio_get(board->keys[i].gpio))
			gpio = board->keys[i].gpio;
	if (!gpio)
		return "power key or resin";
	snprintf(name, sizeof name, "gpio %u", gpio);
	return name;
}

/* The MPM wakes on a level, so a held key waits for its release. */
static void key_wake_arm(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(board->keys); i++)
		if (board->keys[i].gpio && board->keys[i].mpm)
			wake_pin_set(board->keys[i].mpm,
				     gpio_get(board->keys[i].gpio) ? WAKE_PIN_LOW : WAKE_PIN_HIGH);
}

void power_key_irq_init(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(board->keys); i++) {
		unsigned gpio = board->keys[i].gpio;
		if (!gpio)
			continue;
		gpio_config(gpio, 0, GPIO_INPUT, GPIO_PULL_UP, 2);
		gpio_irq_config(gpio, GPIO_IRQ_EDGE_BOTH, key_edge);
		gpio_irq_enable(gpio);
	}
	key_wake_arm();
	pon_apid = spmi_find_apid(0, 0x08);
	if (pon_apid < 0) {
		log_printf("pmic: no interrupt mapping for the power key\n");
		return;
	}
	pmic_write(PON_INT_SET_TYPE, pmic_read(PON_INT_SET_TYPE) | PON_KEYS);
	pmic_write(PON_INT_POLARITY_HIGH, pmic_read(PON_INT_POLARITY_HIGH) | PON_KEYS);
	pmic_write(PON_INT_POLARITY_LOW, pmic_read(PON_INT_POLARITY_LOW) | PON_KEYS);
	spmi_irq_clear(pon_apid, spmi_read_irq_status(pon_apid));
	pmic_write(PON_INT_LATCHED_CLR, PON_KEYS);
	pmic_write(PON_INT_EN_SET, PON_KEYS);
	irq_attach(IRQ_SPMI_PERIPH, spmi_periph_irq);
	spmi_irq_enable(pon_apid);
}

bool power_take_key_irq(uint32_t *edge_t)
{
	if (!key_irq)
		return false;
	key_irq = false;
	*edge_t = key_edge_t;
	key_wake_arm();
	if (pon_apid < 0)
		return true;
	spmi_irq_clear(pon_apid, spmi_read_irq_status(pon_apid));
	pmic_write(PON_INT_LATCHED_CLR, PON_KEYS);
	spmi_irq_enable(pon_apid);
	return true;
}

/* RTC: seconds since the epoch in four little-endian bytes; the counter
 * runs as long as the PMIC has power. Writes go through a stop/start of
 * the counter as the block requires. */
#define RTC_CTRL   0x006046
#define RTC_WRITE  0x006040
#define RTC_READ   0x006048
#define RTC_ENABLE BIT(7)

/* Where the RTC is the secure world's, a write of it hangs the chip, so
 * the time is kept as an offset to the counter in the store, as the
 * vendor's systems do. It is read once the eMMC is up; until then the
 * counter is given as it is. */
#define KEY_RTC_OFFSET "rtc_offset"

static int32_t rtc_offset;
static bool rtc_offset_read;

static void rtc_offset_load(void)
{
	if (rtc_offset_read || !chip->rtc_read_only || !emmc_get_card()->ready)
		return;
	rtc_offset_read = true;
	int32_t v;
	if (kv_get(KEY_RTC_OFFSET, &v, sizeof v) == sizeof v)
		rtc_offset = v;
}

/* The last counter value and when it was read, to go on from while the
 * counter cannot be read. */
static uint32_t counter_last, counter_read_sec;
static bool counter_known;

static void counter_keep(uint32_t counter)
{
	counter_last = counter;
	counter_read_sec = time_s();
	counter_known = true;
}

static int rtc_counter(uint32_t *counter)
{
	uint8_t data[4];
	int ret = spmi_read(RTC_READ, data, sizeof data);
	/* The low byte may have wrapped between the bytes. */
	if (!ret && data[0] == 0)
		ret = spmi_read(RTC_READ, data, sizeof data);
	if (!ret) {
		*counter = data[0] | data[1] << 8 | data[2] << 16 | (uint32_t)data[3] << 24;
		counter_keep(*counter);
		return 0;
	}
	if (!counter_known)
		return ret;
	*counter = counter_last + (time_s() - counter_read_sec);
	return 0;
}

uint32_t rtc_read(void)
{
	uint32_t counter;
	rtc_offset_load();
	return rtc_counter(&counter) ? 0 : counter + (uint32_t)rtc_offset;
}

bool rtc_is_valid(void)
{
	uint32_t counter;
	return counter_known || !rtc_counter(&counter);
}

void rtc_write(uint32_t secs)
{
	if (chip->rtc_read_only) {
		uint32_t counter;
		int ret = rtc_counter(&counter);
		if (ret) {
			log_printf("rtc: not set (%d)\n", ret);
			return;
		}
		rtc_offset_load();
		rtc_offset = (int32_t)(secs - counter);
		if (kv_set(KEY_RTC_OFFSET, &rtc_offset, sizeof rtc_offset))
			log_printf("rtc: offset %ld not stored\n", rtc_offset);
		return;
	}
	uint8_t ctrl;
	uint8_t b[4] = { (uint8_t)secs, (uint8_t)(secs >> 8), (uint8_t)(secs >> 16),
			 (uint8_t)(secs >> 24) };
	int ret = spmi_read(RTC_CTRL, &ctrl, 1);
	if (!ret) {
		pmic_write(RTC_CTRL, ctrl & ~RTC_ENABLE);
		ret = spmi_write(RTC_WRITE, b, 4);
		pmic_write(RTC_CTRL, ctrl | RTC_ENABLE);
	}
	if (ret)
		log_printf("rtc: not set (%d)\n", ret);
	else
		counter_keep(secs);
}

/* Voltage ADC: VBAT_SNS is the pack voltage divided by three; the
 * 0.625 V and 1.25 V references give the absolute calibration. settle is
 * the hardware settling time code, in steps of 100 us. */
#define VADC              0x003100
#define VADC_STATUS       (VADC + 0x08)
#define VADC_MODE_CTRL    (VADC + 0x40)
#define VADC_EN_CTL       (VADC + 0x46)
#define VADC_CHAN_SEL     (VADC + 0x48)
#define VADC_DIG_PARAM    (VADC + 0x50)
#define VADC_HW_SETTLE    (VADC + 0x51)
#define VADC_CONV_REQ     (VADC + 0x52)
#define VADC_FAST_AVG_CTL (VADC + 0x5a)
#define VADC_DATA         (VADC + 0x60)
#define CHAN_VBAT_SNS     6
#define CHAN_REF_625MV    9
#define CHAN_REF_1250MV   10

int pmic_measure_vadc_raw(uint8_t chan, uint8_t settle)
{
	/* The PM660's ADC at 0x3100 is a VADC_HC, with other registers. */
	if (model != PMIC_PM8226 && model != PMIC_PM8916)
		return -ENODEV;
	pmic_write(VADC_MODE_CTRL, 0);
	pmic_write(VADC_CHAN_SEL, chan);
	pmic_write(VADC_DIG_PARAM, 1 << 2);
	pmic_write(VADC_HW_SETTLE, settle);
	pmic_write(VADC_FAST_AVG_CTL, 0);
	pmic_write(VADC_EN_CTL, BIT(7));
	pmic_write(VADC_CONV_REQ, BIT(7));
	for (int i = 0; i < 200; i++) {
		if ((pmic_read(VADC_STATUS) & 3) == 1) {
			uint8_t d[2];
			int ret = spmi_read(VADC_DATA, d, 2);
			pmic_write(VADC_EN_CTL, 0);
			return ret ? -EIO : d[0] | d[1] << 8;
		}
		delay_us(100);
	}
	pmic_write(VADC_EN_CTL, 0);
	return -ETIMEDOUT;
}

uint32_t pmic_measure_battery_mv(void)
{
	int raw_vbat = pmic_measure_vadc_raw(CHAN_VBAT_SNS, 0),
	    c625 = pmic_measure_vadc_raw(CHAN_REF_625MV, 0);
	int c1250 = pmic_measure_vadc_raw(CHAN_REF_1250MV, 0);
	if (raw_vbat < 0 || c625 < 0 || c1250 <= c625)
		return 0;
	int32_t mv = 625 + (int32_t)(raw_vbat - c625) * 625 / (c1250 - c625);
	return (uint32_t)(mv * 3);
}

/* Charger (SMBB on PM8226): the charger, buck, battery interface, USB
 * path and misc peripherals at 0x1000, 0x1100, 0x1200, 0x1300 and 0x1600.
 * Set up with the board's limits for its cell and charging resumed 100 mV
 * below full. Writes to the 0xd0-0xff test registers need SEC_ACCESS first.
 * The hardware end-of-charge logic is overridden, so the poll ends the
 * charge itself, trims the regulation voltage and restarts charging. */
#define SMBB_CHGR            0x001000
#define SMBB_BUCK            0x001100
#define SMBB_BAT_IF          0x001200
#define SMBB_USB             0x001300
#define SMBB_MISC            0x001600
#define SMBB_RT_STS          0x10
#define SMBB_SEC_ACCESS      0xd0
#define SMBB_SEC_UNLOCK      0xa5
#define CHGR_VDD_MAX         (SMBB_CHGR + 0x40)
#define CHGR_VDD_SAFE        (SMBB_CHGR + 0x41)
#define CHGR_IBAT_MAX        (SMBB_CHGR + 0x44)
#define CHGR_IBAT_SAFE       (SMBB_CHGR + 0x45)
#define CHGR_VIN_MIN         (SMBB_CHGR + 0x47)
#define CHGR_CHG_CTRL        (SMBB_CHGR + 0x49)
#define CHGR_CHG_FAILED      (SMBB_CHGR + 0x4a)
#define CHGR_IBAT_TERM       (SMBB_CHGR + 0x5b)
#define CHGR_VBAT_DET        (SMBB_CHGR + 0x5d)
#define CHGR_TCHG_MAX_EN     (SMBB_CHGR + 0x60)
#define CHGR_TCHG_MAX        (SMBB_CHGR + 0x61)
#define CHGR_WDOG_TIME       (SMBB_CHGR + 0x62)
#define CHGR_TRICKLE_CLAMP   (SMBB_CHGR + 0xe3)
#define CHGR_CHG_OVR0        (SMBB_CHGR + 0xed)
#define CHGR_COMP_OVR1       (SMBB_CHGR + 0xee)
#define BUCK_VBAT_REG_MODE   (SMBB_BUCK + 0x74)
#define BUCK_VCHG_OV         (SMBB_BUCK + 0x77)
#define BUCK_COMP_OVRIDE1    (SMBB_BUCK + 0xeb)
#define BUCK_CTRL_TRIM1      (SMBB_BUCK + 0xf1)
#define BAT_IF_PRES_STATUS   (SMBB_BAT_IF + 0x08)
#define BAT_IF_BPD_CTRL      (SMBB_BAT_IF + 0x48)
#define BAT_IF_VREF_THM_CTRL (SMBB_BAT_IF + 0x4a)
#define BAT_IF_BTC_CTRL      (SMBB_BAT_IF + 0x49)
#define BTC_ENABLED          BIT(7)
#define BAT_IF_BATFET_CTRL4  (SMBB_BAT_IF + 0x93)
#define USB_OVP_CTL          (SMBB_USB + 0x42)
#define USB_IMAX             (SMBB_USB + 0x44)
#define USB_SUSP             (SMBB_USB + 0x47)
#define USB_ENUM_T_STOP      (SMBB_USB + 0x4e)
#define USB_OCP_THR          (SMBB_USB + 0x52)
#define USB_CHG_GONE_REV_BST (SMBB_USB + 0xed)
#define MISC_REVISION2       (SMBB_MISC + 0x01)
#define MISC_BOOT_DONE       (SMBB_MISC + 0x42)
#define CHGR_RT_FAILED       BIT(6)
#define CHGR_RT_FAST         BIT(5)
#define CHGR_RT_TRICKLE      BIT(4)
#define CHGR_RT_VBAT_DET_LOW BIT(0)
#define BUCK_RT_VDD_LOOP     BIT(6)
#define BAT_IF_RT_FET_ON     BIT(2)
#define BAT_IF_RT_TEMP_OK    BIT(1)
#define BAT_IF_RT_PRESENT    BIT(0)
#define USB_RT_CHG_GONE      BIT(2)
#define USB_RT_VALID         BIT(1)
#define CHG_EN               BIT(7)
#define CHG_ON_BAT_FORCE     BIT(0)
#define VDDMAX_MV            (vddmax_mv ? vddmax_mv : board->chg.vdd_max_mv)
#define VDDSAFE_MV           (board->chg.vdd_safe_mv)
#define VINMIN_MV            (board->chg.vin_min_mv)
#define IBATMAX_MA           (ibatmax_ma ? ibatmax_ma : board->chg.ibat_max_ma)
#define IBATSAFE_MA          (board->chg.ibat_safe_ma)
#define ITERM_MA             (board->chg.iterm_ma)
#define RESUME_DELTA_MV      100
#define VBATDET_ERR_MV       50
#define TCHG_MINS            150
#define USB_WALL_MA          500
#define RESUME_PERCENT       99
#define EOC_PERIOD_MS        10000
#define EOC_COUNT            10
#define TRIM_MAX_DELTA_MV    80

/* The board's limits land on a register step; board.h's BOARD_CHG_CHECK
 * checks each table. */

static uint8_t trim_center;
static bool have_trim_center;
static uint16_t vddmax_mv, ibatmax_ma;
static int32_t vddmax_delta_mv;
static bool usb_present, fast_on, chg_done, chg_failed, resuming, eoc_active;
static unsigned eoc_count, vbat_low_count;
static uint32_t poll_t, eoc_t, arb_t, done_t;
static bool arb_wait, done_wait;
static int32_t vbatdet_mv;
static bool vbatdet_pending, bypass_pending, release_pending;
static bool therm_bias_missing;

/* In steps of 100 mA, but 1 is 150 mA. Sturgeon does not charge at 0 (100 mA). */
static uint8_t input_limit;

static int smbb_merge(uint32_t addr, uint8_t mask, uint8_t *val)
{
	uint8_t old;
	if (mask == 0xff)
		return 0;
	int ret = spmi_read(addr, &old, 1);
	if (!ret)
		*val = (uint8_t)((old & ~mask) | (*val & mask));
	return ret;
}

static int smbb_update(uint32_t addr, uint8_t mask, uint8_t val)
{
	int ret = smbb_merge(addr, mask, &val);
	return ret ? ret : spmi_write(addr, &val, 1);
}

static int smbb_update_secure(uint32_t addr, uint8_t mask, uint8_t val)
{
	static const uint8_t unlock = SMBB_SEC_UNLOCK;
	int ret = smbb_merge(addr, mask, &val);
	if (!ret)
		ret = spmi_write((addr & ~0xffu) + SMBB_SEC_ACCESS, &unlock, 1);
	return ret ? ret : spmi_write(addr, &val, 1);
}

struct smbb_setting {
	uint32_t addr;
	uint8_t mask, val;
	bool secure;
};

/* Goes on after a failure, and returns the first one. */
static int smbb_apply(const struct smbb_setting *settings, unsigned count)
{
	int first_error = 0;
	for (unsigned i = 0; i < count; i++) {
		const struct smbb_setting *setting = &settings[i];
		int ret = (setting->secure ? smbb_update_secure : smbb_update)(
			setting->addr, setting->mask, setting->val);
		if (!first_error)
			first_error = ret;
	}
	return first_error;
}

static bool inhibited, limits_set, paths_set, usb_set, charge_wanted, charge_set;

static void charge_set_enabled(bool enabled)
{
	uint8_t ctrl = enabled && !inhibited && limits_set ? CHG_EN : 0;
	charge_wanted = enabled;
	int ret = smbb_merge(CHGR_CHG_CTRL, CHG_EN, &ctrl);
	/* Charging still has to stop with the register unread. */
	if (!ret || !ctrl)
		ret = spmi_write(CHGR_CHG_CTRL, &ctrl, 1);
	charge_set = !ret;
}

/* Held off, the enable bit is written again each time, so a write that
 * did not take is not left standing. */
void pmic_charger_inhibit(bool on)
{
	if (on == inhibited && !on)
		return;
	inhibited = on;
	charge_set_enabled(!chg_done);
	if (on && (pmic_read(CHGR_CHG_CTRL) & CHG_EN))
		log_printf("charger: still enabled after holding it off\n");
}

static int force_run_on_battery(bool forced)
{
	uint8_t present;
	int ret = spmi_read(BAT_IF_PRES_STATUS, &present, 1);
	if (ret || !(present & BIT(7)))
		return ret;
	return smbb_update(CHGR_CHG_CTRL, CHG_ON_BAT_FORCE, forced ? CHG_ON_BAT_FORCE : 0);
}

static void run_on_battery_release(void)
{
	release_pending = force_run_on_battery(false) != 0;
}

static void vbatdet_set(int32_t mv)
{
	vbatdet_mv = mv;
	vbatdet_pending = smbb_update(CHGR_VBAT_DET, 0xff, (uint8_t)((mv - 3240) / 20)) != 0;
}

/* Fails only without the voltage itself set; the trim can wait. */
static int vddmax_set(int32_t delta_mv)
{
	int ret = smbb_update(CHGR_VDD_MAX, 0xff, (uint8_t)((VDDMAX_MV - 3240) / 10));
	if (!have_trim_center) {
		uint8_t trim_reg;
		if (spmi_read(BUCK_CTRL_TRIM1, &trim_reg, 1))
			return ret;
		trim_center = trim_reg >> 4;
		have_trim_center = true;
	}
	int32_t trim = trim_center + delta_mv / 10;
	if (!smbb_update_secure(BUCK_CTRL_TRIM1, 0xf0,
				(uint8_t)((trim < 0  ? 0 :
					   trim > 15 ? 15 :
						       trim)
					  << 4)))
		vddmax_delta_mv = delta_mv;
	return ret;
}

static void vddmax_adjust(int32_t vbat_mv)
{
	int32_t delta = VDDMAX_MV - 4 - vbat_mv;
	if (delta > 0 && delta < 8)
		return;
	int32_t closest = (delta + (delta > 0 ? 5 : -5)) / 10 * 10;
	int32_t new_delta_mv = vddmax_delta_mv + closest;
	if (new_delta_mv > TRIM_MAX_DELTA_MV)
		new_delta_mv = TRIM_MAX_DELTA_MV;
	if (new_delta_mv < -TRIM_MAX_DELTA_MV)
		new_delta_mv = -TRIM_MAX_DELTA_MV;
	vddmax_set(new_delta_mv);
}

static void vbatdet_set_bypass(bool enabled)
{
	bypass_pending = smbb_update_secure(CHGR_COMP_OVR1, 0xff, enabled ? 0x01 : 0) != 0;
}

static void usb_path_set(void)
{
	const struct smbb_setting attached[] = {
		{ USB_ENUM_T_STOP, BIT(0), BIT(0), false },
		{ USB_IMAX, 0xff, input_limit, false },
		{ BAT_IF_BATFET_CTRL4, 0xc0, 0, false },
	};
	static const struct smbb_setting detached[] = {
		{ USB_SUSP, BIT(0), 0, false },
		{ USB_IMAX, 0xff, 0, false },
		{ BAT_IF_BATFET_CTRL4, 0xc0, 0x40, false },
	};
	usb_set = !(usb_present ? smbb_apply(attached, ARRAY_SIZE(attached)) :
				  smbb_apply(detached, ARRAY_SIZE(detached)));
}

static void input_limit_lower(void)
{
	if (input_limit <= 1)
		return;
	input_limit--;
	usb_path_set();
	log_printf("charger: input dropped, limit %u mA\n",
		   input_limit == 1 ? 150 : input_limit * 100);
}

static void usb_changed(bool present)
{
	usb_present = present;
	input_limit = USB_WALL_MA / 100;
	chg_done = false;
	chg_failed = false;
	usb_path_set();
	eoc_active = present;
	if (present)
		eoc_t = time_ms();
}

static bool charging_now(uint8_t chg, uint8_t bat)
{
	if (!(bat & BAT_IF_RT_TEMP_OK))
		return false;
	return ((chg & CHGR_RT_TRICKLE) && !(bat & BAT_IF_RT_FET_ON)) ||
	       ((chg & CHGR_RT_FAST) && (bat & BAT_IF_RT_FET_ON));
}

const char *pmic_read_charger_status(void)
{
	static char text[96];
	uint8_t chg = pmic_read(SMBB_CHGR + SMBB_RT_STS),
		bat = pmic_read(SMBB_BAT_IF + SMBB_RT_STS);
	uint8_t usb = pmic_read(SMBB_USB + SMBB_RT_STS);
	const char *state = "not charging";
	if (!(bat & BAT_IF_RT_TEMP_OK))
		state = "not charging, temperature out of range";
	else if (charging_now(chg, bat))
		state = chg & CHGR_RT_FAST ? "fast charging" : "trickle charging";
	else if ((chg & CHGR_RT_FAILED) || chg_failed)
		state = "charge failed";
	else if ((usb & USB_RT_VALID) && chg_done)
		state = "charged";
	snprintf(text, sizeof text, "usb %s%s, battery %s, %s",
		 usb & USB_RT_VALID ? "valid" : "absent",
		 usb & USB_RT_CHG_GONE ? " (charger gone)" : "",
		 bat & BAT_IF_RT_PRESENT ? "present" : "absent", state);
	return text;
}

bool pmic_is_charging(void)
{
	static bool charging;
	uint8_t chg, bat;
	if (!spmi_read(SMBB_CHGR + SMBB_RT_STS, &chg, 1) &&
	    !spmi_read(SMBB_BAT_IF + SMBB_RT_STS, &bat, 1))
		charging = charging_now(chg, bat);
	return charging;
}

/* The PM660's USB input reports a cable in with its plug-in bit. */
#define USB_IN (model == PMIC_PM660 ? BIT(4) : USB_RT_VALID)

bool vbus_is_present(void)
{
	static bool present;
	uint8_t usb;
	if (!spmi_read(SMBB_USB + SMBB_RT_STS, &usb, 1))
		present = usb & USB_IN;
	return present;
}

/* The USB path's valid interrupt on its rising edge only, so a cable
 * plugged in wakes the watch from its deepest sleep too. */
#define USB_INT_SET_TYPE      (SMBB_USB + 0x11)
#define USB_INT_POLARITY_HIGH (SMBB_USB + 0x12)
#define USB_INT_POLARITY_LOW  (SMBB_USB + 0x13)
#define USB_INT_LATCHED_CLR   (SMBB_USB + 0x14)
#define USB_INT_EN_SET        (SMBB_USB + 0x15)

void vbus_irq_init(void)
{
	usb_apid = spmi_find_apid(0, SMBB_USB >> 8);
	if (usb_apid < 0) {
		log_printf("pmic: no interrupt mapping for USB\n");
		return;
	}
	pmic_write(USB_INT_SET_TYPE, pmic_read(USB_INT_SET_TYPE) | USB_IN);
	pmic_write(USB_INT_POLARITY_HIGH, pmic_read(USB_INT_POLARITY_HIGH) | USB_IN);
	pmic_write(USB_INT_POLARITY_LOW, pmic_read(USB_INT_POLARITY_LOW) & ~USB_IN);
	spmi_irq_clear(usb_apid, spmi_read_irq_status(usb_apid));
	pmic_write(USB_INT_LATCHED_CLR, USB_IN);
	pmic_write(USB_INT_EN_SET, USB_IN);
	spmi_irq_enable(usb_apid);
}

/* Whether the USB interrupt fired since the last call. */
bool vbus_take_irq(void)
{
	if (!usb_irq)
		return false;
	usb_irq = false;
	spmi_irq_clear(usb_apid, spmi_read_irq_status(usb_apid));
	pmic_write(USB_INT_LATCHED_CLR, USB_IN);
	spmi_irq_enable(usb_apid);
	return true;
}

int pmic_read_battery_status(void)
{
	if (pmic_is_charging())
		return BAT_CHARGING;
	return vbus_is_present() && chg_done ? BAT_FULL : BAT_DISCHARGING;
}

/* Charging stays off until all of these are in. */
static void charger_set_limits(void)
{
	const struct smbb_setting settings[] = {
		{ CHGR_VIN_MIN, 0x3f, (uint8_t)(0x0c + (VINMIN_MV - 4000) / 50), false },
		{ CHGR_VDD_SAFE, 0xff, (uint8_t)((VDDSAFE_MV - 3240) / 10), false },
		{ CHGR_VDD_MAX, 0xff, (uint8_t)((VDDMAX_MV - 3240) / 10), false },
		{ CHGR_IBAT_MAX, 0x3f, (uint8_t)(IBATMAX_MA / 50), false },
		{ CHGR_IBAT_SAFE, 0x3f, (uint8_t)(IBATSAFE_MA / 50), false },
		{ CHGR_TCHG_MAX_EN, BIT(7), 0, false },
		{ CHGR_TCHG_MAX, 0x7f, TCHG_MINS / 4 - 1, false },
		{ CHGR_TCHG_MAX_EN, BIT(7), BIT(7), false },
		{ CHGR_WDOG_TIME, 0xff, 0xa0, false },
		{ CHGR_IBAT_TERM, 0xff, 0x08, false },
		{ CHGR_CHG_OVR0, 0xff, 0, true },
		{ CHGR_TRICKLE_CLAMP, 0xff, 0, true },
	};
	limits_set = !smbb_apply(settings, ARRAY_SIZE(settings));
}

static void charger_set_paths(void)
{
	static const struct smbb_setting settings[] = {
		{ BUCK_COMP_OVRIDE1, 0xc0, 0x80, true },
		{ BUCK_VBAT_REG_MODE, BIT(0), BIT(0), false },
		{ BUCK_VCHG_OV, 0xff, 0, true },
		{ BAT_IF_BPD_CTRL, 0x03, BIT(1), false },
		{ USB_OVP_CTL, 0x03, 0x03, false },
		{ USB_ENUM_T_STOP, BIT(0), BIT(0), false },
		{ USB_CHG_GONE_REV_BST, 0xff, 0x80, true },
		{ USB_OCP_THR, 0x03, 0, false },
		{ MISC_BOOT_DONE, BIT(7), BIT(7), false },
	};
	int bias_ret = smbb_update(BAT_IF_VREF_THM_CTRL, 0xc0, 0xc0);
	if (!bias_ret)
		therm_bias_missing = false;
	paths_set = !smbb_apply(settings, ARRAY_SIZE(settings)) && !bias_ret;
	if (board->chg.no_thermistor && smbb_update(BAT_IF_BTC_CTRL, BTC_ENABLED, 0))
		paths_set = false;
}

bool pmic_has_therm_bias(void)
{
	return !therm_bias_missing;
}

/* What did not get through is tried again at each poll. */
static void charger_retry(void)
{
	if (!limits_set) {
		charger_set_limits();
		if (limits_set)
			charge_set = false;
	}
	if (!paths_set)
		charger_set_paths();
	if (!charge_set)
		charge_set_enabled(charge_wanted);
	if (vbatdet_pending)
		vbatdet_set(vbatdet_mv);
	if (bypass_pending)
		vbatdet_set_bypass(fast_on);
	if (release_pending)
		run_on_battery_release();
}

void pmic_charger_configure(void)
{
	vbatdet_set(VDDMAX_MV - RESUME_DELTA_MV);
	charger_set_limits();
	if (!limits_set)
		log_printf("charger: limits not set, charging kept off\n");
	have_trim_center = false;
	therm_bias_missing = true;
	charger_set_paths();

	charge_set_enabled(true);
	run_on_battery_release();
	vddmax_delta_mv = 0;
	vddmax_set(vddmax_delta_mv);
	usb_changed(pmic_read(SMBB_USB + SMBB_RT_STS) & USB_RT_VALID);
	poll_t = time_ms();

	log_printf(
		"charger: rev %02x boot %02x ctrl %02x vmax %u vsafe %u vbatdet %u imax %u isafe %u vinmin %u usb imax %u trim %u\n",
		pmic_read(MISC_REVISION2), pmic_read(MISC_BOOT_DONE), pmic_read(CHGR_CHG_CTRL),
		pmic_read(CHGR_VDD_MAX), pmic_read(CHGR_VDD_SAFE), pmic_read(CHGR_VBAT_DET),
		pmic_read(CHGR_IBAT_MAX), pmic_read(CHGR_IBAT_SAFE), pmic_read(CHGR_VIN_MIN),
		pmic_read(USB_IMAX), trim_center);
}

/* Charger upkeep, at most once a second: follows USB plug and unplug,
 * restarts the charger after a charger-gone glitch or a failed charge,
 * ends the charge every ten seconds once the current in constant voltage
 * stays under the termination current, and restarts it when the state of
 * charge drops below 99 %. */
static void eoc_check(uint8_t chg, uint8_t bat)
{
	uint8_t buck;
	charge_set_enabled(true);
	if (!(bat & BAT_IF_RT_FET_ON) || !(chg & (CHGR_RT_FAST | CHGR_RT_TRICKLE))) {
		eoc_active = false;
		return;
	}
	int32_t battery_ua, voltage_mv = (int32_t)pmic_measure_battery_mv();
	if (!voltage_mv || pmic_measure_battery_ua(&battery_ua) ||
	    spmi_read(SMBB_BUCK + SMBB_RT_STS, &buck, 1))
		return;
	int32_t current_ma = battery_ua / 1000;
	if (!(chg & CHGR_RT_VBAT_DET_LOW) &&
	    voltage_mv < VDDMAX_MV - RESUME_DELTA_MV - VBATDET_ERR_MV) {
		if (++vbat_low_count >= EOC_COUNT)
			eoc_active = false;
		return;
	}
	vbat_low_count = 0;
	if (buck & BUCK_RT_VDD_LOOP)
		vddmax_adjust(voltage_mv);
	if (!(buck & BUCK_RT_VDD_LOOP) || -current_ma > ITERM_MA || current_ma > 0) {
		eoc_count = 0;
		return;
	}
	if (eoc_count++ < EOC_COUNT)
		return;
	log_printf("charger: end of charge at %ld mV, %ld mA\n", voltage_mv, current_ma);
	chg_done = true;
	charge_set_enabled(false);
	fast_on = false;
	vbatdet_set_bypass(false);
	done_wait = true;
	done_t = time_ms();
	eoc_active = false;
}

void pmic_charger_limits(uint16_t vdd_mv, uint16_t ibat_ma)
{
	if (vdd_mv == vddmax_mv && ibat_ma == ibatmax_ma)
		return;
	vddmax_mv = vdd_mv;
	ibatmax_ma = ibat_ma;
	int vdd_ret = vddmax_set(vddmax_delta_mv);
	vbatdet_set(VDDMAX_MV + (resuming ? RESUME_DELTA_MV : -RESUME_DELTA_MV));
	if (smbb_update(CHGR_IBAT_MAX, 0x3f, (uint8_t)(IBATMAX_MA / 50)) || vdd_ret) {
		limits_set = false;
		charge_set_enabled(charge_wanted);
		log_printf("charger: limits not set, charging kept off\n");
	}
	log_printf("charger: %u mV, %u mA\n", VDDMAX_MV, IBATMAX_MA);
}

void pmic_charger_poll(uint32_t soc)
{
	uint32_t now = time_ms();
	if (now - poll_t < 1000)
		return;
	poll_t = now;
	charger_retry();
	uint8_t chg, bat, usb;
	if (spmi_read(SMBB_CHGR + SMBB_RT_STS, &chg, 1) ||
	    spmi_read(SMBB_BAT_IF + SMBB_RT_STS, &bat, 1) ||
	    spmi_read(SMBB_USB + SMBB_RT_STS, &usb, 1))
		return;

	bool changed = !!(usb & USB_RT_VALID) != usb_present;
	if (changed)
		usb_changed(usb & USB_RT_VALID);
	else if (!usb_set)
		usb_path_set();

	if (done_wait && now - done_t >= 2000) {
		done_wait = false;
		charge_set_enabled(true);
	}

	if (arb_wait && now - arb_t >= 1000) {
		arb_wait = false;
		if (!chg_done)
			charge_set_enabled(true);
		run_on_battery_release();
	} else if (!arb_wait && usb_present && (usb & USB_RT_CHG_GONE)) {
		charge_set_enabled(false);
		force_run_on_battery(true);
		/* With the cable out it is gone too, which can still show here. */
		if (!changed)
			input_limit_lower();
		arb_wait = true;
		arb_t = now;
	}

	if (chg & CHGR_RT_FAILED) {
		log_printf("charger: charge failed, restarting\n");
		chg_failed = true;
		smbb_update(CHGR_CHG_FAILED, BIT(7), BIT(7));
	}

	bool fast = chg & CHGR_RT_FAST;
	if (fast != fast_on) {
		fast_on = fast;
		vbatdet_set_bypass(fast);
		if (fast) {
			chg_done = false;
			chg_failed = false;
			if (resuming) {
				resuming = false;
				vbatdet_set(VDDMAX_MV - RESUME_DELTA_MV);
			}
			eoc_active = true;
			eoc_t = now;
			eoc_count = vbat_low_count = 0;
		}
	}
	if (chg & CHGR_RT_TRICKLE)
		chg_done = false;

	if (!usb_present || now - eoc_t < EOC_PERIOD_MS)
		return;
	eoc_t = now;
	if (eoc_active && !done_wait && !arb_wait) {
		eoc_check(chg, bat);
		if (!eoc_active)
			eoc_count = vbat_low_count = 0;
		return;
	}
	if (resuming && !(chg & (CHGR_RT_FAST | CHGR_RT_TRICKLE)))
		resuming = false;
	if (inhibited || !limits_set || charging_now(chg, bat) || resuming || done_wait ||
	    arb_wait || !(bat & BAT_IF_RT_PRESENT))
		return;
	if (soc <= RESUME_PERCENT) {
		log_printf("charger: resuming at %lu%%\n", soc);
		resuming = true;
		vbatdet_set(VDDMAX_MV + RESUME_DELTA_MV);
		charge_set_enabled(true);
	}
}

/* Battery current through the current ADC across the external sense
 * resistor (the board's rsense_uohm): each reading is calibrated with a
 * gain conversion (17.857 mV reference) and an offset conversion of the
 * same input with its terminals shorted. */
#define IADC               0x003600
#define IADC_STATUS1       (IADC + 0x08)
#define IADC_MODE_CTL      (IADC + 0x40)
#define IADC_EN_CTL1       (IADC + 0x46)
#define IADC_CH_SEL        (IADC + 0x48)
#define IADC_DIG_PARAM     (IADC + 0x50)
#define IADC_HW_SETTLE     (IADC + 0x51)
#define IADC_CONV_REQ      (IADC + 0x52)
#define IADC_FAST_AVG_CTL  (IADC + 0x5a)
#define IADC_DATA          (IADC + 0x60)
#define IADC_CH_EXT_RSENSE 1
#define IADC_CH_GAIN       3
#define IADC_CH_EXT_OFFSET 5
#define IADC_GAIN_UV       17857
#define RSENSE_UOHM        ((int)board->rsense_uohm)

static int iadc_raw(uint8_t chan)
{
	pmic_write(IADC_MODE_CTL, BIT(0));
	pmic_write(IADC_CH_SEL, chan);
	pmic_write(IADC_DIG_PARAM, 0);
	pmic_write(IADC_HW_SETTLE, 0);
	pmic_write(IADC_FAST_AVG_CTL, 0);
	pmic_write(IADC_EN_CTL1, BIT(7));
	pmic_write(IADC_CONV_REQ, BIT(7));
	for (int i = 0; i < 100; i++) {
		delay_us(100);
		if ((pmic_read(IADC_STATUS1) & 3) == 1) {
			uint8_t d[2];
			int ret = spmi_read(IADC_DATA, d, 2);
			pmic_write(IADC_EN_CTL1, 0);
			return ret ? -EIO : d[0] | d[1] << 8;
		}
	}
	pmic_write(IADC_EN_CTL1, 0);
	return -ETIMEDOUT;
}

/* The battery monitor's counters take their zero from the current ADC's
 * offset trim, which drifts with temperature: measure the offset with
 * the inputs shorted and store it, as the vendor's driver does every
 * five minutes. One conversion wanders by several codes, and each code
 * moves the counter by about half a milliampere, so the trim is the mean
 * of 64 conversions; it is written only when it changes and read back. */
#define IADC_SEC_ACCESS (IADC + 0xd0)
#define IADC_OFFSET_MSB (IADC + 0xf2)
#define IADC_OFFSET_LSB (IADC + 0xf3)
#define TRIM_SAMPLES    64

void pmic_iadc_trim(void)
{
	int32_t sum = 0;
	for (int i = 0; i < TRIM_SAMPLES; i++) {
		int v = iadc_raw(IADC_CH_EXT_OFFSET);
		if (v < 0)
			return;
		sum += v;
	}
	int off = (int)((sum + TRIM_SAMPLES / 2) / TRIM_SAMPLES);
	int stored = pmic_read(IADC_OFFSET_MSB) << 8 | pmic_read(IADC_OFFSET_LSB);
	if (off == stored)
		return;
	pmic_write(IADC_SEC_ACCESS, 0xa5);
	pmic_write(IADC_OFFSET_MSB, off >> 8);
	pmic_write(IADC_SEC_ACCESS, 0xa5);
	pmic_write(IADC_OFFSET_LSB, off & 0xff);
	stored = pmic_read(IADC_OFFSET_MSB) << 8 | pmic_read(IADC_OFFSET_LSB);
	if (stored != (off & 0xffff))
		log_printf("pmic: iadc trim %04x did not stick, reads %04x\n", off & 0xffff,
			   stored);
}

/* Gain conversion minus offset conversion, or 0. */
int pmic_measure_iadc_gain(void)
{
	int gain = iadc_raw(IADC_CH_GAIN), off = iadc_raw(IADC_CH_EXT_OFFSET);
	return gain < 0 || off < 0 || gain <= off ? 0 : gain - off;
}

int pmic_measure_battery_ua(int32_t *battery_ua)
{
	int gain = iadc_raw(IADC_CH_GAIN), off = iadc_raw(IADC_CH_EXT_OFFSET),
	    raw = iadc_raw(IADC_CH_EXT_RSENSE);
	if (gain < 0 || off < 0 || raw < 0 || gain == off)
		return -EIO;
	int64_t uv = (int64_t)(int16_t)(raw - off) * IADC_GAIN_UV / (int16_t)(gain - off);
	*battery_ua = -(int32_t)(uv * 1000000 / RSENSE_UOHM);
	return 0;
}

/* Shadow coulomb counter of the battery monitor: a 36-bit signed sum of
 * the sense resistor voltage that the PMIC keeps up on its own, also
 * while the SoC sleeps. One count is 5.42535 uV over 56 sleep clock
 * cycles. Unlike the main counter, which the fuel gauge restarts, only
 * software clears it. The output registers are held while they are
 * read. */
#define BMS_CC_DATA_CTL    0x004042
#define BMS_SW_CC_DATA0    0x0040a8
#define BMS_HOLD_OREG_DATA BIT(0)

static int cc_raw(int64_t *cc_count)
{
	uint8_t data[5];
	pmic_write(BMS_CC_DATA_CTL, BMS_HOLD_OREG_DATA);
	delay_us(100);
	int ret = spmi_read(BMS_SW_CC_DATA0, data, 5);
	pmic_write(BMS_CC_DATA_CTL, 0);
	if (ret)
		return ret;
	uint64_t count = data[0] | (uint64_t)data[1] << 8 | (uint64_t)data[2] << 16 |
			 (uint64_t)data[3] << 24 | (uint64_t)(data[4] & 0xf) << 32;
	*cc_count = (int64_t)(count << 28) >> 28;
	return 0;
}

/* Average since the previous call, positive while the battery discharges.
 * With the counter unread the previous average again, and the next one
 * covers the time since. */
int32_t pmic_take_battery_avg_ua(void)
{
	static int64_t last;
	static uint32_t last_t;
	static int32_t avg_ua;
	int64_t cc_count;
	if (cc_raw(&cc_count))
		return avg_ua;
	uint32_t now = time_ms(), ms = now - last_t;
	int64_t uas = (cc_count - last) * 542535 * 56 / 32764 * 10 / RSENSE_UOHM;
	bool first = !last_t;
	last = cc_count;
	last_t = now;
	avg_ua = first || !ms ? 0 : (int32_t)(uas * 1000 / ms);
	return avg_ua;
}
