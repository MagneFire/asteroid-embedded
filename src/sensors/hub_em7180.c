/* Sensor hub: a PNI EM7180 (SENtral) at 0x28 on BSC3, with a BMI055 and
 * an AK09911 on its own bus. It has no EEPROM: at every boot it is reset
 * and its RAM image uploaded in 32-bit words sent big endian, the hub's
 * CRC-32 of them checked against the image header, then its CPU run.
 * The image is Sony's, built into the vendor kernel: em718x.fw from the
 * system partition if there is one, else it is found in the kernel of
 * the recovery (or boot) partition, an Android boot image whose zImage
 * holds the kernel gzipped. That is inflated into DRAM nothing else
 * uses, and the image found by its header and CRC.
 *
 * Unlike the EM7184 there is no event FIFO: every output has its own
 * registers, the quaternion at 0x00, then magnetometer, accelerometer,
 * gyroscope, each with a timestamp, and the three features Sony's image
 * runs at 0x2a: any motion, the step counter and wrist tilt. The steps'
 * upper 16 bits are in a register of Sony's at 0x4e. A sensor runs while
 * its rate register is non-zero; a feature interrupts only with bit 7 of
 * its rate set. Parameters are flat, 32 bits each, written with bit 7
 * of the request set while the algorithm control register asks for the
 * transfer. The event status register says what is new and reading it
 * releases the interrupt, gpio 111 on a rising edge, which only flags
 * the main loop. Asleep, the hub is told the AP is suspended and only a
 * tilt interrupts; the steps are read again on waking and once a minute
 * meanwhile, and an accelerometer sample is read when asked for. Deep
 * off the wrist it stands by as the vendor's driver holds it with no
 * sensor enabled: every rate at zero and the algorithm in standby.
 * There is no heart rate sensor. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "hub.h"
#include "off_wrist.h"
#include "fmath.h"
#include "lib/bytes.h"
#include "lib/crc32.h"
#include "lib/inflate.h"
#include "storage/emmc.h"
#include "storage/firmware.h"

#define BUS      (board->hub_pins.i2c.bus)
#define ADDR     (board->hub_pins.i2c.addr)
#define GPIO_IRQ (board->hub_pins.irq)
#define WAKE_PIN (board->hub_pins.mpm)
#define FIRMWARE "em718x.fw"
#define BUS_HZ   400000

#define REG_QUAT         0x00
#define REG_ACCEL        0x1a
#define REG_FEATURES     0x2a
#define REG_QUAT_DIV     0x32
#define REG_EVENTS       0x33
#define REG_HOST_CTL     0x34
#define REG_EV_STATUS    0x35
#define REG_CENTRAL      0x37
#define REG_FEATURE_FLAG 0x39
#define REG_PARAM_ACK    0x3a
#define REG_CAL_STATUS   0x4d
#define REG_STEPS_HIGH   0x4e
#define REG_ERROR        0x50
#define REG_ALGO         0x54
#define REG_RATE_MAG     0x55
#define REG_RATE_ACCEL   0x56
#define REG_RATE_GYRO    0x57
#define REG_RATE_STEP    0x59
#define REG_RATE_TILT    0x5a
#define REG_PARAM_LOAD   0x60
#define REG_PARAM_REQ    0x64
#define REG_AP_STATE     0x69
#define REG_VERSION      0x70
#define REG_PRODUCT_ID   0x90
#define REG_UPLOAD_ADDR  0x94
#define REG_UPLOAD_DATA  0x96
#define REG_CRC          0x97
#define REG_RESET        0x9b

#define EV_RESET        BIT(0)
#define EV_ERROR        BIT(1)
#define EV_QUAT         BIT(2)
#define EV_ACCEL        BIT(4)
#define EV_FEATURE      BIT(6)
#define HOST_RUN        BIT(0)
#define HOST_UPLOAD     BIT(1)
#define CENTRAL_STANDBY BIT(3)
#define ALGO_STANDBY    BIT(0)
#define ALGO_ENU        BIT(5)
#define ALGO_TRANSFER   BIT(7)
#define RATE_REPORT     BIT(7)
#define AP_SUSPENDED    BIT(0)
#define PARAM_WRITE     0x80

#define FEATURE_STEP 1
#define FEATURE_TILT 2
#define FEATURES     3

#define STEP_RATE_HZ    1
#define TILT_RATE_HZ    1
#define ACCEL_RATE      1  /* in 10 Hz */
#define COMPASS_ACCEL   10 /* 100 Hz, as is the gyroscope */
#define COMPASS_MAG_HZ  25
#define COMPASS_QUAT    4 /* every fifth gyroscope sample */
#define RATE_GAP_MS     50
#define LSB_PER_G       2048
#define PARAM_TRIES     10
#define PARAM_WAIT_MS   9
#define UPLOAD_CHUNK    32
#define RESET_MS        1000
#define PIN_STUCK_MS    100
#define ASLEEP_STEPS_MS 60000
#define RESTARTS        3

#define FW_SIGNATURE 0x652a
#define FW_HEADER    16
#define FW_MAX       24576

/* Free DRAM above the UI heap: the compressed kernel, then room for it
 * inflated, which is 12 MB for the stock and AsteroidOS kernels. */
#define SCRATCH_IN       HUB_SCRATCH_BASE
#define SCRATCH_IN_SIZE  0x00c00000u
#define SCRATCH_OUT      (SCRATCH_IN + SCRATCH_IN_SIZE)
#define SCRATCH_OUT_SIZE 0x01400000u
_Static_assert(SCRATCH_IN_SIZE + SCRATCH_OUT_SIZE <= HUB_SCRATCH_SIZE, "hub scratch overflow");
_Static_assert(SCRATCH_OUT + SCRATCH_OUT_SIZE <= DRAM_END, "hub scratch outside DRAM");

#define BOOT_MAGIC    "ANDROID!"
#define BOOT_GZ_TRIES 4
#define GZ_FEXTRA     BIT(2)
#define GZ_FNAME      BIT(3)
#define GZ_FCOMMENT   BIT(4)
#define GZ_FHCRC      BIT(1)
#define GZ_FRESERVED  0xe0u

enum state {
	S_OFF,
	S_READY,
	S_FAILED
};

enum rate {
	R_MAG,
	R_ACCEL,
	R_GYRO,
	R_QUAT,
	R_STEP,
	R_TILT,
	R_COUNT
};

static const uint8_t rate_regs[R_COUNT] = { REG_RATE_MAG, REG_RATE_ACCEL, REG_RATE_GYRO,
					    REG_QUAT_DIV, REG_RATE_STEP,  REG_RATE_TILT };

static enum state state;
static bool bus_ok, ap_suspended, accel_on, compass_on, tilt_on = true;
static enum off_wrist_state wrist = OFF_WRIST_ACTIVE;
static uint8_t product[2], version[4], features, algo = ALGO_ENU | ALGO_STANDBY, events_on;
static uint8_t rates[R_COUNT], step_rate = STEP_RATE_HZ, tilt_rate = TILT_RATE_HZ;
static uint32_t rate_t[R_COUNT];
static unsigned restarts, step_idx = FEATURE_STEP, tilt_idx = FEATURE_TILT;

static uint8_t fw_buf[FW_MAX] __attribute__((aligned(4)));
static const uint8_t *firmware;
static uint32_t fw_size, fw_crc;
static const char *fw_from = "none";

static volatile bool pending;
static volatile uint32_t irqs;
static uint32_t read_t, steps_t, errors, tilts, step_drops;
static uint32_t steps = HUB_NONE, step_base, step_raw, step_stop_raw;
static uint16_t tilt_prev, accel_t;
static bool tilted, accel_new, quat_new, step_paused, step_resumed, have_accel_t;
static int16_t accel[3];
static float quat[4];
static uint8_t cal_status;

static int wr(uint8_t reg, const void *p, unsigned n)
{
	uint8_t buf[1 + 4];
	if (n > 4)
		return I2C_REFUSED;
	buf[0] = reg;
	memcpy(buf + 1, p, n);
	return i2c_xfer(BUS, ADDR, buf, n + 1, NULL, 0);
}

/* The image's size if p holds one whose CRC matches, else 0. */
static uint32_t image_check(const uint8_t *p, uint32_t n)
{
	if (n < FW_HEADER || le16(p) != FW_SIGNATURE)
		return 0;
	uint32_t text = le16(p + 12);
	if (!text || text % 4 || FW_HEADER + text > n || FW_HEADER + text > FW_MAX)
		return 0;
	return crc32_words(p + FW_HEADER, text) == le32(p + 4) ? FW_HEADER + text : 0;
}

static int part_open(const char *name, uint32_t *first, uint32_t *count)
{
	int ret;
	if ((!emmc_get_card()->ready && (ret = emmc_init(true))) ||
	    (!emmc_part_get_count() && (ret = emmc_part_scan())))
		return ret;
	return emmc_part_find(name, first, count);
}

/* Where the deflate data of a gzip member starts, 0 if it is not one. */
static uint32_t gzip_body(const uint8_t *p, uint32_t n)
{
	if (n < 18 || p[0] != 0x1f || p[1] != 0x8b || p[2] != 8 || (p[3] & GZ_FRESERVED))
		return 0;
	uint32_t i = 10;
	if (p[3] & GZ_FEXTRA)
		i += 2 + le16(p + i);
	if (p[3] & GZ_FNAME)
		while (i < n && p[i++])
			;
	if (p[3] & GZ_FCOMMENT)
		while (i < n && p[i++])
			;
	if (p[3] & GZ_FHCRC)
		i += 2;
	return i < n ? i : 0;
}

static bool image_in_kernel(const uint8_t *k, uint32_t n)
{
	for (uint32_t off = 0; off + FW_HEADER <= n; off += 4) {
		if (le16(k + off) != FW_SIGNATURE)
			continue;
		uint32_t size = image_check(k + off, n - off);
		if (size) {
			memcpy(fw_buf, k + off, size);
			firmware = fw_buf;
			fw_size = size;
			log_printf("hub: image at %08lx of the kernel\n", (unsigned long)off);
			return true;
		}
	}
	return false;
}

static bool image_from_part(const char *name)
{
	uint8_t *in = (uint8_t *)(uintptr_t)SCRATCH_IN, *out = (uint8_t *)(uintptr_t)SCRATCH_OUT;
	uint32_t first, count, t0 = time_ms();
	int ret = part_open(name, &first, &count);
	if (!ret)
		ret = emmc_read(first, 1, in);
	if (ret || memcmp(in, BOOT_MAGIC, 8)) {
		log_printf("hub: %s: no boot image (%d)\n", name, ret);
		return false;
	}
	uint32_t ksize = le32(in + 8), page = le32(in + 36);
	uint32_t page_sectors = page / EMMC_BLOCK;
	uint32_t k_sectors = (ksize + EMMC_BLOCK - 1) / EMMC_BLOCK;
	if (page < EMMC_BLOCK || page % EMMC_BLOCK || !ksize || ksize > SCRATCH_IN_SIZE ||
	    page_sectors >= count || k_sectors > count - page_sectors) {
		log_printf("hub: %s: kernel of %lu bytes, page %lu\n", name, (unsigned long)ksize,
			   (unsigned long)page);
		return false;
	}
	if ((ret = emmc_read(first + page_sectors, k_sectors, in))) {
		log_printf("hub: %s: kernel read %d\n", name, ret);
		return false;
	}
	unsigned tries = 0;
	for (uint32_t off = 0; off + 18 <= ksize && tries < BOOT_GZ_TRIES; off++) {
		uint32_t body = gzip_body(in + off, ksize - off);
		if (!body)
			continue;
		tries++;
		size_t len;
		wdt_arm(15000, 16000, NULL);
		ret = deflate_decode(in + off + body, ksize - off - body, out, SCRATCH_OUT_SIZE,
				     &len, NULL);
		wdt_arm(3000, 4000, NULL);
		if (ret) {
			log_printf("hub: %s: gzip at %08lx: %s\n", name, (unsigned long)off,
				   inflate_strerror(ret));
			continue;
		}
		log_printf("hub: %s: kernel of %lu bytes inflated in %lu ms\n", name,
			   (unsigned long)len, (unsigned long)(time_ms() - t0));
		if (image_in_kernel(out, (uint32_t)len)) {
			fw_from = name;
			return true;
		}
	}
	log_printf("hub: %s: no hub image in the kernel\n", name);
	return false;
}

static bool image_get(void)
{
	if (firmware)
		return true;
	uint32_t size;
	const uint8_t *p = firmware_get(FIRMWARE, &size);
	if (p && (fw_size = image_check(p, size))) {
		firmware = p;
		fw_from = "system";
		return true;
	}
	if (p)
		log_printf("hub: %s: not a hub image (%lu bytes)\n", FIRMWARE, (unsigned long)size);
	return image_from_part("recovery") || image_from_part("boot");
}

static int param_load(uint8_t param, uint32_t v)
{
	uint8_t le[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
	uint8_t want = param | PARAM_WRITE, ack = 0;
	int ret = wr(REG_PARAM_LOAD, le, sizeof le);
	if (!ret)
		ret = i2c_reg_write(BUS, ADDR, REG_PARAM_REQ, want);
	if (!ret)
		ret = i2c_reg_write(BUS, ADDR, REG_ALGO, ALGO_TRANSFER);
	if (!ret) {
		delay_ms(1);
		for (unsigned i = 0;
		     !(ret = i2c_reg_read(BUS, ADDR, REG_PARAM_ACK, &ack, 1)) && ack != want; i++) {
			if (i == PARAM_TRIES) {
				ret = -ETIMEDOUT;
				break;
			}
			delay_ms(PARAM_WAIT_MS);
		}
	}
	i2c_reg_write(BUS, ADDR, REG_ALGO, algo);
	i2c_reg_write(BUS, ADDR, REG_PARAM_REQ, 0);
	return ret;
}

/* A rate register, no sooner than 50 ms after its last change. */
static int rate_set(enum rate s, uint8_t v)
{
	if (v == rates[s])
		return 0;
	uint32_t gone = time_ms() - rate_t[s];
	if (gone < RATE_GAP_MS)
		delay_ms(RATE_GAP_MS - gone);
	int ret = i2c_reg_write(BUS, ADDR, rate_regs[s], v);
	if (!ret) {
		rates[s] = v;
		rate_t[s] = time_ms();
	}
	return ret;
}

static int steps_read(void);

/* A counter whose rate goes to zero may start again from zero. */
static int step_rate_set(uint8_t v)
{
	if (rates[R_STEP] && !v) {
		steps_read();
		step_stop_raw = step_raw;
		step_paused = true;
	}
	int ret = rate_set(R_STEP, v);
	if (!ret && v && step_paused) {
		step_paused = false;
		step_resumed = true;
	}
	return ret;
}

static bool deep_off_wrist(void)
{
	return !compass_on && wrist == OFF_WRIST_DEEP;
}

/* The sensors as the users want them, and the interrupts for what is
 * wanted now: while asleep a tilt only, and nothing deep off the wrist.
 * Otherwise the accelerometer stays at 10 Hz or higher so the step
 * counter and wrist-tilt features keep running, which also keeps the
 * algorithm out of standby. */
static int apply(void)
{
	bool step_report = !ap_suspended;
	bool off = ap_suspended && deep_off_wrist(), standby = off && !accel_on;
	bool tilt = tilt_on && !off;
	int ret = 0;
	ret |= step_rate_set(off ? 0 : (uint8_t)(step_rate | (step_report ? RATE_REPORT : 0)));
	ret |= rate_set(R_TILT, tilt ? (uint8_t)(tilt_rate | RATE_REPORT) : 0);
	ret |= rate_set(R_ACCEL, compass_on ? COMPASS_ACCEL : standby ? 0 : ACCEL_RATE);
	ret |= rate_set(R_GYRO, compass_on ? COMPASS_ACCEL : 0);
	ret |= rate_set(R_MAG, compass_on ? COMPASS_MAG_HZ : 0);
	ret |= rate_set(R_QUAT, compass_on ? COMPASS_QUAT : 0);
	uint8_t a = standby ? (uint8_t)(algo | ALGO_STANDBY) : (uint8_t)(algo & ~ALGO_STANDBY);
	if (a != algo && !i2c_reg_write(BUS, ADDR, REG_ALGO, a))
		algo = a;
	uint8_t ev = EV_RESET | EV_ERROR | (tilt || step_report ? EV_FEATURE : 0);
	if (!ap_suspended)
		ev |= compass_on ? EV_QUAT : accel_on ? EV_ACCEL : 0;
	if (ev != events_on && !i2c_reg_write(BUS, ADDR, REG_EVENTS, ev))
		events_on = ev;
	return ret;
}

/* Rates and events changed while the AP counts as suspended reach the
 * hub's wake mask only once that is told again. */
static int reapply(void)
{
	if (ap_suspended)
		i2c_reg_write(BUS, ADDR, REG_AP_STATE, 0);
	int ret = apply();
	if (ap_suspended)
		ret |= i2c_reg_write(BUS, ADDR, REG_AP_STATE, AP_SUSPENDED);
	return ret;
}

/* The upper half from Sony's register, read on both sides of the lower
 * one so that a carry between them is not missed. */
static int steps_read(void)
{
	uint8_t hi[2], f[8], again[2];
	for (unsigned i = 0; i < 3; i++) {
		int ret = i2c_reg_read(BUS, ADDR, REG_STEPS_HIGH, hi, 2);
		if (!ret)
			ret = i2c_reg_read(BUS, ADDR, REG_FEATURES, f, sizeof f);
		if (!ret)
			ret = i2c_reg_read(BUS, ADDR, REG_STEPS_HIGH, again, 2);
		if (ret)
			return ret;
		if (le16(hi) == le16(again)) {
			uint32_t raw = (uint32_t)le16(hi) << 16 | le16(f + 2 * step_idx);
			steps_t = time_ms();
			if (step_resumed) {
				if (raw < step_stop_raw) {
					step_base += step_stop_raw;
					step_resumed = false;
				} else if (raw > step_stop_raw) {
					step_resumed = false;
				} else {
					return 0;
				}
			} else if (steps != HUB_NONE && raw < step_raw) {
				step_drops++;
				return 0;
			}
			step_raw = raw;
			steps = step_base + step_raw;
			return 0;
		}
	}
	return -EIO;
}

static void pin_irq(unsigned pin)
{
	irqs++;
	gpio_irq_ack(GPIO_IRQ);
	pending = true;
}

/* Which of the feature words a feature's data is in, as the vendor's
 * driver has it for the number of features the image runs. */
static unsigned feature_word(unsigned n, unsigned f)
{
	return n == 3 ? f : n == 2 ? (f ? 2 : 0) : 0;
}

/* Reset, upload, check, run, then the vendor's parameters. */
static bool boot(void)
{
	if (!image_get()) {
		log_printf("hub: no hub image\n");
		return false;
	}
	fw_crc = le32(firmware + 4);
	uint8_t st = 0, c[4];
	uint32_t t0 = time_ms();
	int ret = i2c_reg_write(BUS, ADDR, REG_RESET, 1);
	do {
		delay_ms(10);
		wdt_feed();
		ret = i2c_reg_read(BUS, ADDR, REG_CENTRAL, &st, 1);
	} while ((ret || !(st & CENTRAL_STANDBY)) && time_ms() - t0 < RESET_MS);
	log_printf("hub: reset, status %02x (%d) after %lu ms\n", st, ret,
		   (unsigned long)(time_ms() - t0));
	uint8_t zero[2] = { 0, 0 }, buf[1 + UPLOAD_CHUNK];
	unsigned step = UPLOAD_CHUNK;
	buf[0] = REG_UPLOAD_DATA;
	t0 = time_ms();
	ret = wr(REG_UPLOAD_ADDR, zero, sizeof zero);
	if (!ret)
		ret = i2c_reg_write(BUS, ADDR, REG_HOST_CTL, HOST_UPLOAD);
	for (uint32_t off = FW_HEADER; !ret && off < fw_size;) {
		unsigned n = fw_size - off < step ? fw_size - off : step;
		for (unsigned i = 0; i < n; i++)
			buf[1 + i] = firmware[off + (i ^ 3)];
		ret = i2c_xfer(BUS, ADDR, buf, n + 1, NULL, 0);
		if (ret == I2C_REFUSED && step > 4) {
			step /= 2;
			ret = 0;
		} else if (!ret) {
			off += n;
			wdt_feed();
		}
	}
	if (!ret)
		ret = i2c_reg_write(BUS, ADDR, REG_HOST_CTL, 0);
	if (!ret)
		ret = i2c_reg_read(BUS, ADDR, REG_CRC, c, 4);
	if (ret || le32(c) != fw_crc) {
		log_printf("hub: upload failed (%d), crc %08lx, image %08lx\n", ret,
			   ret ? 0ul : (unsigned long)le32(c), (unsigned long)fw_crc);
		return false;
	}
	log_printf("hub: %lu bytes from %s uploaded in %lu ms, %u per write, crc %08lx\n",
		   (unsigned long)(fw_size - FW_HEADER), fw_from, (unsigned long)(time_ms() - t0),
		   step, (unsigned long)fw_crc);
	algo = ALGO_ENU | ALGO_STANDBY;
	if ((ret = i2c_reg_write(BUS, ADDR, REG_ALGO, algo)) ||
	    (ret = i2c_reg_write(BUS, ADDR, REG_HOST_CTL, HOST_RUN))) {
		log_printf("hub: cpu run failed (%d)\n", ret);
		return false;
	}

	static const struct {
		uint8_t param;
		uint32_t value;
	} params[] = { { 52, 0x40000000u }, { 60, 0x40d00000u } };

	for (unsigned i = 0; i < ARRAY_SIZE(params); i++) {
		ret = param_load(params[i].param, params[i].value);
		if (ret)
			ret = param_load(params[i].param, params[i].value);
		if (ret)
			log_printf("hub: parameter %u not set (%d)\n", params[i].param, ret);
	}
	if (!i2c_reg_read(BUS, ADDR, REG_VERSION, version, sizeof version))
		log_printf("hub: rom %04x ram %04x\n", le16(version), le16(version + 2));
	ret = i2c_reg_read(BUS, ADDR, REG_FEATURE_FLAG, &features, 1);
	unsigned n = 0;
	for (unsigned i = 0; i < 6; i++)
		n += !!(features & BIT(i));
	step_idx = feature_word(n, FEATURE_STEP);
	tilt_idx = feature_word(n, FEATURE_TILT);
	log_printf("hub: features %02x (%d), steps in word %u, tilt in word %u\n", features, ret,
		   step_idx, tilt_idx);
	if (n != FEATURES)
		log_printf("hub: expected %u features\n", FEATURES);
	memset(rates, 0, sizeof rates);
	events_on = 0;
	step_paused = step_resumed = false;
	return true;
}

static void configure(void)
{
	if (steps != HUB_NONE)
		step_base = steps;
	step_raw = 0;
	int ret = apply();
	log_printf("hub: step counter at %u Hz, tilt %s (%d)\n", step_rate, tilt_on ? "on" : "off",
		   ret);
	/* What the status says of the reset and upload is old news. */
	uint8_t f[8];
	i2c_reg_read(BUS, ADDR, REG_EV_STATUS, f, 1);
	if (!i2c_reg_read(BUS, ADDR, REG_FEATURES, f, sizeof f))
		tilt_prev = le16(f + 2 * tilt_idx);
	steps_read();
	gpio_irq_config(GPIO_IRQ, GPIO_IRQ_EDGE_RISING, pin_irq);
	if (WAKE_PIN)
		wake_pin_set(WAKE_PIN, WAKE_PIN_HIGH);
	read_t = time_ms();
	state = S_READY;
	pending = true;
	gpio_irq_enable(GPIO_IRQ);
}

static void restart(const char *why, unsigned v)
{
	log_printf("hub: %s %02x, restarting\n", why, v);
	gpio_irq_disable(GPIO_IRQ);
	state = S_FAILED;
	if (++restarts > RESTARTS || !boot()) {
		log_printf("hub: given up after %u restarts\n", restarts);
		return;
	}
	configure();
}

static bool em7180_init(void)
{
	if (board->hub_pins.ldo && regulator_enable(board->hub_pins.ldo, board->hub_pins.ldo_uv)) {
		log_printf("hub: supply not on\n");
		regulator_disable(board->hub_pins.ldo);
		state = S_FAILED;
		return false;
	}
	gpio_config(GPIO_IRQ, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	int ret = i2c_init(BUS, board->hub_pins.i2c.sda, board->hub_pins.i2c.scl,
			   board->hub_pins.i2c.func, BUS_HZ);
	if (!ret)
		ret = i2c_reg_read(BUS, ADDR, REG_PRODUCT_ID, product, sizeof product);
	if (ret) {
		log_printf("hub: no answer on i2c (%d)\n", ret);
		state = S_FAILED;
		return false;
	}
	bus_ok = true;
	log_printf("hub: product %02x revision %02x, irq %u\n", product[0], product[1],
		   gpio_get(GPIO_IRQ));
	if (!boot()) {
		state = S_FAILED;
		return false;
	}
	configure();
	return true;
}

static void features_read(void)
{
	uint8_t f[8];
	if (i2c_reg_read(BUS, ADDR, REG_FEATURES, f, sizeof f)) {
		errors++;
		return;
	}
	uint16_t tilt = le16(f + 2 * tilt_idx);
	if (tilt_on && tilt && tilt != tilt_prev) {
		tilts++;
		tilted = true;
	}
	tilt_prev = tilt;
	if (steps_read())
		errors++;
}

/* Asleep the sample is read without its event, so one whose timestamp
 * has not moved on is from before the hub stood by. */
static void accel_read(bool new_only)
{
	uint8_t a[8];
	if (i2c_reg_read(BUS, ADDR, REG_ACCEL, a, sizeof a)) {
		errors++;
		return;
	}
	if (new_only && have_accel_t && le16(a + 6) == accel_t)
		return;
	accel_t = le16(a + 6);
	have_accel_t = true;
	/* The hub's z points into the screen. */
	for (int i = 0; i < 3; i++) {
		int32_t v = (int16_t)le16(a + 2 * i) * 1000 / LSB_PER_G;
		accel[i] = (int16_t)(i == 2 ? -v : v);
	}
	accel_new = true;
}

static void quat_read(void)
{
	uint8_t q[16];
	if (i2c_reg_read(BUS, ADDR, REG_QUAT, q, sizeof q) ||
	    i2c_reg_read(BUS, ADDR, REG_CAL_STATUS, &cal_status, 1)) {
		errors++;
		return;
	}
	for (int i = 0; i < 4; i++) {
		uint32_t w = le32(q + 4 * i);
		memcpy(&quat[i], &w, sizeof w);
	}
	quat_new = true;
}

static void em7180_poll(void)
{
	if (state != S_READY)
		return;
	uint32_t now = time_ms();
	if (ap_suspended && rates[R_STEP] && now - steps_t >= ASLEEP_STEPS_MS) {
		steps_t = now;
		if (steps_read())
			errors++;
	}
	if (!pending && !(gpio_get(GPIO_IRQ) && now - read_t >= PIN_STUCK_MS))
		return;
	pending = false;
	read_t = now;
	uint8_t st[4];
	if (i2c_reg_read(BUS, ADDR, REG_EV_STATUS, st, sizeof st)) {
		errors++;
		return;
	}
	if (st[0] & EV_RESET) {
		restart("reset, status", st[0]);
		return;
	}
	if (st[0] & EV_ERROR) {
		uint8_t err = 0;
		i2c_reg_read(BUS, ADDR, REG_ERROR, &err, 1);
		restart("error", err);
		return;
	}
	if (st[0] & EV_FEATURE)
		features_read();
	if (accel_on && !ap_suspended)
		accel_read(false);
	if (compass_on && !ap_suspended)
		quat_read();
}

/* For the bench: one byte reads that register and returns its value,
 * more write the rest to the register in the first. */
static int em7180_send(const uint8_t *p, unsigned n)
{
	if (!bus_ok || !n || n > 5)
		return -EINVAL;
	uint8_t v = 0;
	int ret = n == 1 ? i2c_reg_read(BUS, ADDR, p[0], &v, 1) : wr(p[0], p + 1, n - 1);
	return ret ? ret : v;
}

/* The hub keeps its own time and needs no wall clock. */
static void em7180_set_time(void)
{
}

static uint32_t em7180_steps(void)
{
	return steps;
}

static void em7180_heart_rate_set_enabled(bool enabled)
{
}

static uint32_t em7180_heart_rate(uint8_t *status, unsigned *readings)
{
	if (status)
		*status = 0;
	if (readings)
		*readings = 0;
	return HUB_NONE;
}

static bool em7180_tilted(void)
{
	bool t = tilted;
	tilted = false;
	return t;
}

static bool em7180_tilt_set_enabled(bool enabled)
{
	if (state != S_READY) {
		tilt_on = enabled;
		return true;
	}
	bool was = tilt_on;
	tilt_on = enabled;
	if (reapply()) {
		tilt_on = was;
		return false;
	}
	if (enabled && !was) {
		uint8_t f[8];
		tilt_prev = i2c_reg_read(BUS, ADDR, REG_FEATURES, f, sizeof f) ?
				    0 :
				    le16(f + 2 * tilt_idx);
	}
	tilted = false;
	return true;
}

static void em7180_off_wrist(int w)
{
	bool was = deep_off_wrist();
	wrist = (enum off_wrist_state)w;
	if (state == S_READY && ap_suspended && deep_off_wrist() != was && reapply())
		log_printf("hub: standby off the wrist not set\n");
}

static void em7180_accel_set_enabled(bool enabled)
{
	if (enabled == accel_on)
		return;
	accel_on = enabled;
	accel_new = false;
	if (state == S_READY && apply())
		log_printf("hub: accelerometer not %s\n", enabled ? "on" : "off");
}

/* The newest sample since the last call, in mg: x to the right of the
 * screen, y to its top, z out of it. */
static bool em7180_accel(int16_t v[3])
{
	if (!accel_on)
		return false;
	if (ap_suspended && !accel_new && state == S_READY)
		accel_read(true);
	if (!accel_new)
		return false;
	memcpy(v, accel, sizeof accel);
	accel_new = false;
	return true;
}

static void em7180_compass_set_enabled(bool enabled)
{
	if (enabled == compass_on)
		return;
	compass_on = enabled;
	quat_new = false;
	if (state == S_READY && apply())
		log_printf("hub: compass not %s\n", enabled ? "on" : "off");
}

/* The heading of the screen's top from the ENU quaternion: the device's
 * y axis in the world's east and north. */
static int em7180_heading(float *degrees)
{
	if (!compass_on || !quat_new)
		return -1;
	float x = quat[0], y = quat[1], z = quat[2], w = quat[3];
	float east = 2 * (x * y - w * z), north = 1 - 2 * (x * x + z * z);
	float h = fm_atan2(east, north) * 180 / FM_PI;
	*degrees = h < 0 ? h + 360 : h;
	unsigned accuracy = cal_status >> 5;
	return accuracy > 3 ? 3 : (int)accuracy;
}

static bool em7180_can_power_collapse(void)
{
	if (state != S_READY)
		return true;
	return !pending && !(gpio_get(GPIO_IRQ) && time_ms() - read_t < 5 * PIN_STUCK_MS);
}

/* Only a tilt interrupts while the AP is suspended; the steps keep
 * counting and are read again on waking. */
static void em7180_asleep(bool asleep)
{
	if (state != S_READY || asleep == ap_suspended)
		return;
	bool was = ap_suspended;
	ap_suspended = asleep;
	int ret = apply();
	if (!ret)
		ret = i2c_reg_write(BUS, ADDR, REG_AP_STATE, asleep ? AP_SUSPENDED : 0);
	if (ret) {
		ap_suspended = was;
		log_printf("hub: ap %s not told (%d)\n", asleep ? "asleep" : "awake", ret);
		return;
	}
	if (!asleep && steps_read())
		errors++;
}

static void em7180_device_changed(struct device_state now, struct device_state was)
{
	if (now.awake != was.awake)
		em7180_asleep(!now.awake);
	if (now.wrist != was.wrist)
		em7180_off_wrist(now.wrist);
}

static int em7180_option(const char *name, uint32_t v)
{
	if (!strcmp(name, "step_rate") && v && v < RATE_REPORT)
		step_rate = (uint8_t)v;
	else if (!strcmp(name, "tilt_rate") && v && v < RATE_REPORT)
		tilt_rate = (uint8_t)v;
	else
		return -EINVAL;
	return state == S_READY ? apply() : 0;
}

static void em7180_status(say_fn say)
{
	static const char *const names[] = { "off", "ready", "failed" };
	say("hub: %s, product %02x rev %02x, rom %04x ram %04x, image %s crc %08lx, %u restarts\n",
	    names[state], product[0], product[1], le16(version), le16(version + 2), fw_from,
	    (unsigned long)fw_crc, restarts);
	if (bus_ok) {
		uint8_t st[4] = { 0 }, err = 0, a = 0, ap = 0, ev = 0;
		int ret = i2c_reg_read(BUS, ADDR, REG_EV_STATUS, st, sizeof st);
		if (!ret)
			ret = i2c_reg_read(BUS, ADDR, REG_ERROR, &err, 1);
		if (!ret)
			ret = i2c_reg_read(BUS, ADDR, REG_ALGO, &a, 1);
		if (!ret)
			ret = i2c_reg_read(BUS, ADDR, REG_AP_STATE, &ap, 1);
		if (!ret)
			ret = i2c_reg_read(BUS, ADDR, REG_EVENTS, &ev, 1);
		say("hub: events %02x status %02x sensors %02x central %02x algo %02x, error %02x, control %02x, ap %02x (%d)\n",
		    ev, st[0], st[1], st[2], st[3], err, a, ap, ret);
	}
	say("hub: features %02x, steps %ld (raw %lu, %lu drops), %lu tilts, %lu irqs, %lu errors, rates %u %u %u %u %u %u, ap %s, irq pin %u\n",
	    features, steps == HUB_NONE ? -1L : (long)steps, (unsigned long)step_raw,
	    (unsigned long)step_drops, (unsigned long)tilts, (unsigned long)irqs,
	    (unsigned long)errors, rates[R_MAG], rates[R_ACCEL], rates[R_GYRO], rates[R_QUAT],
	    rates[R_STEP], rates[R_TILT], ap_suspended ? "suspended" : "awake", gpio_get(GPIO_IRQ));
	say("hub: accelerometer %s %d %d %d, compass %s, quaternion %d %d %d %d (x1000), cal %02x\n",
	    accel_on ? "on" : "off", accel[0], accel[1], accel[2], compass_on ? "on" : "off",
	    (int)(quat[0] * 1000), (int)(quat[1] * 1000), (int)(quat[2] * 1000),
	    (int)(quat[3] * 1000), cal_status);
}

const struct hub_driver hub_em7180 = {
	.init = em7180_init,
	.poll = em7180_poll,
	.send = em7180_send,
	.set_time = em7180_set_time,
	.get_steps = em7180_steps,
	.heart_rate_set_enabled = em7180_heart_rate_set_enabled,
	.get_heart_rate = em7180_heart_rate,
	.take_tilt = em7180_tilted,
	.tilt_set_enabled = em7180_tilt_set_enabled,
	.accel_set_enabled = em7180_accel_set_enabled,
	.take_accel = em7180_accel,
	.can_power_collapse = em7180_can_power_collapse,
	.device_changed = em7180_device_changed,
	.status = em7180_status,
	.option = em7180_option,
	.compass_set_enabled = em7180_compass_set_enabled,
	.get_heading = em7180_heading,
};
