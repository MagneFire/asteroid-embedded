/* dory's motion sensors without a hub: an ST LIS3DSH accelerometer and an
 * InvenSense MPU9250 on the same I2C bus. The MPU9250 comes out of reset
 * with its gyro and accelerometer running, so it is put to sleep until
 * the compass wants it; its supply stays on, as its I/O supply is shared
 * and must not be above it. The LIS3DSH runs the vendor's wrist tilt program in its two
 * state machines, at 25 Hz: SM1 latches INT1 once the screen's top edge
 * has been more than 0.49 g up for 300 ms, SM2 hands back to SM1 once it
 * has dropped again. A tilt with the screen facing down is dropped. INT1
 * is level high until OUTS1 is read, and the line is an MPM wake pin, so
 * it wakes the watch from power collapse. Screen on, the pins are off and
 * the output registers give the accelerometer for the nightstand turn. */
#include "asteroid.h"
#include "board/board.h"
#include "lib/bytes.h"
#include "sensors/compass.h"
#include "sensors/fusion.h"

#define BUS         (board->hub_pins.i2c.bus)
#define ADDR        (board->hub_pins.i2c.addr)
#define GPIO_IRQ    (board->hub_pins.irq)
#define MPM_PIN_IRQ (board->hub_pins.mpm)
#define BUS_HZ      400000

#define WHO_AM_I    0x0f
#define WHO_AM_I_ID 0x3f
#define STAT        0x18
#define CTRL_REG4   0x20
#define CTRL_REG1   0x21
#define CTRL_REG2   0x22
#define CTRL_REG3   0x23
#define CTRL_REG5   0x24
#define CTRL_REG6   0x25
#define OUT_X_L     0x28
#define TIM2_1      0x52
#define TIM1_1      0x54
#define OUTS1       0x5f
#define OUTS2       0x7f
#define INT_OFF     0x40 /* active high, latched, both pins off */
#define INT_ON      0x58 /* the same with INT1 and INT2 on */
#define ADD_INC     0x10

#define MPU_ADDR          0x68
#define MPU_LDO           19
#define MPU_UV            3000000
#define MPU_SMPLRT_DIV    0x19
#define MPU_CONFIG        0x1a
#define MPU_GYRO_CONFIG   0x1b
#define MPU_ACCEL_CONFIG  0x1c
#define MPU_ACCEL_CONFIG2 0x1d
#define MPU_INT_PIN_CFG   0x37
#define MPU_INT_ENABLE    0x38
#define MPU_ACCEL_XOUT_H  0x3b
#define MPU_USER_CTRL     0x6a
#define MPU_PWR_MGMT_1    0x6b
#define MPU_PWR_MGMT_2    0x6c
#define MPU_WHO_AM_I      0x75
#define MPU_SLEEP         0x40
#define MPU_CLK_PLL       0x01
#define MPU_BYPASS        0x02
#define MPU_DIV_50HZ      19
#define MPU_DLPF_41HZ     0x03
#define MPU_GYRO_2000DPS  0x18
#define MPU_ACCEL_8G      0x10
#define GYRO_TO_RADS      (3.14159265f / 180 / 16.4f)

#define AK_ADDR         0x0f
#define AK_WIA          0x00
#define AK_ST1          0x02
#define AK_CNTL1        0x0a
#define AK_ASAX         0x10
#define AK_ID           0x48
#define AK_POWER_DOWN   0x00
#define AK_FUSE_ROM     0x0f
#define AK_16BIT_100HZ  0x16
#define AK_ST2_HOFL     0x08
#define AK_UT_PER_COUNT 0.15f

#define COMPASS_MS     20
#define FIELD_STALE_MS 500

#define ACCEL_MS 100

/* The vendor's setup, register and value, in its order, at 25 Hz in place
 * of its 100 Hz: the timers count samples, so its 300 ms and 2 s become
 * 8 and 50. The outputs update in whole samples, so a read never mixes
 * two. */
static const uint8_t program[][2] = {
	{ CTRL_REG1, 0x00 }, { CTRL_REG2, 0x00 },    { CTRL_REG3, INT_OFF }, { 0x57, 0x20 },
	{ 0x5a, 0x80 },      { 0x5b, 0x20 },         { 0x77, 0x20 },         { 0x7a, 0x80 },
	{ 0x7b, 0x20 },      { TIM1_1, 0x08 },       { TIM2_1, 0x32 },       { 0x40, 0x05 },
	{ 0x41, 0x71 },      { 0x42, 0x88 },         { 0x43, 0xff },         { 0x44, 0x11 },
	{ 0x60, 0xff },      { 0x61, 0x33 },         { 0x62, 0x07 },         { 0x63, 0x51 },
	{ 0x64, 0x88 },      { 0x65, 0x44 },         { 0x66, 0x11 },         { CTRL_REG4, 0x4f },
	{ CTRL_REG5, 0x00 }, { CTRL_REG6, ADD_INC }, { CTRL_REG3, INT_ON },  { CTRL_REG1, 0x01 },
	{ CTRL_REG2, 0x09 },
};

static bool ready, tilt_enabled, tilted, accel_wanted;
static volatile bool pending;
static uint8_t mpu_was = 0xff;
static bool ak_ready, compass_wanted, compass_up, compass_ready;
static struct compass compass;
static struct fusion fusion;
static float asa[3] = { 1, 1, 1 }, field[3];
static int field_accuracy = -1;
static uint32_t compass_due, compass_t, field_t, compass_errors;
static uint32_t tilts, dropped, irqs, errors, accel_t;
static unsigned clear_fails;

static int rd(uint8_t addr, uint8_t reg, uint8_t *v, unsigned n)
{
	int ret = i2c_reg_read(BUS, addr, reg, v, n);
	if (ret)
		errors++;
	return ret;
}

static int wr(uint8_t addr, uint8_t reg, uint8_t v)
{
	int ret = i2c_reg_write(BUS, addr, reg, v);
	if (ret)
		errors++;
	return ret;
}

/* Device axes from the chip's: x is chip Y, y is chip X, z is minus chip Z. */
static bool sample(int16_t v[3])
{
	uint8_t b[6];
	if (rd(ADDR, OUT_X_L, b, 6))
		return false;
	int16_t cx = (int16_t)(b[0] | b[1] << 8), cy = (int16_t)(b[2] | b[3] << 8),
		cz = (int16_t)(b[4] | b[5] << 8);
	v[0] = cy;
	v[1] = cx;
	v[2] = (int16_t)(cz == INT16_MIN ? INT16_MAX : -cz);
	return true;
}

static void pin_irq(unsigned pin)
{
	irqs++;
	gpio_irq_disable(GPIO_IRQ);
	pending = true;
}

static int ak_mode(uint8_t m)
{
	int ret = wr(AK_ADDR, AK_CNTL1, AK_POWER_DOWN);
	delay_us(100);
	return ret || m == AK_POWER_DOWN ? ret : wr(AK_ADDR, AK_CNTL1, m);
}

static bool ak_probe(void)
{
	uint8_t id = 0, fuse[3];
	if (rd(AK_ADDR, AK_WIA, &id, 1) || id != AK_ID) {
		log_printf("motion: no ak8963 (id %02x)\n", id);
		return false;
	}
	if (ak_mode(AK_FUSE_ROM) || rd(AK_ADDR, AK_ASAX, fuse, 3) || ak_mode(AK_POWER_DOWN))
		return false;
	for (int i = 0; i < 3; i++)
		asa[i] = ((float)fuse[i] - 128) / 256 + 1;
	log_printf("motion: ak8963, asa %02x %02x %02x\n", fuse[0], fuse[1], fuse[2]);
	return true;
}

/* The AK8963 is only reachable over the bypass, set while the chip is awake. */
static void mpu_sleep(void)
{
	uint8_t id = 0;
	regulator_enable(MPU_LDO, MPU_UV);
	if (rd(MPU_ADDR, MPU_WHO_AM_I, &id, 1) || rd(MPU_ADDR, MPU_PWR_MGMT_1, &mpu_was, 1)) {
		log_printf("motion: mpu9250 not found\n");
		return;
	}
	if (!wr(MPU_ADDR, MPU_PWR_MGMT_1, MPU_CLK_PLL) && !wr(MPU_ADDR, MPU_USER_CTRL, 0) &&
	    !wr(MPU_ADDR, MPU_INT_ENABLE, 0) && !wr(MPU_ADDR, MPU_INT_PIN_CFG, MPU_BYPASS))
		ak_ready = ak_probe();
	int ret = wr(MPU_ADDR, MPU_PWR_MGMT_1, MPU_SLEEP);
	log_printf("motion: mpu9250 id %02x, pwr_mgmt_1 %02x, %s\n", id, mpu_was,
		   ret ? "not put to sleep" : "put to sleep");
}

static bool compass_power(bool on)
{
	uint8_t a = MPU_ADDR;
	int e = 0;
	if (!on) {
		e |= ak_mode(AK_POWER_DOWN);
		e |= wr(a, MPU_PWR_MGMT_1, MPU_SLEEP);
		return !e;
	}
	e |= wr(a, MPU_PWR_MGMT_1, MPU_CLK_PLL);
	e |= wr(a, MPU_PWR_MGMT_2, 0);
	e |= wr(a, MPU_CONFIG, MPU_DLPF_41HZ);
	e |= wr(a, MPU_SMPLRT_DIV, MPU_DIV_50HZ);
	e |= wr(a, MPU_GYRO_CONFIG, MPU_GYRO_2000DPS);
	e |= wr(a, MPU_ACCEL_CONFIG, MPU_ACCEL_8G);
	e |= wr(a, MPU_ACCEL_CONFIG2, MPU_DLPF_41HZ);
	e |= wr(a, MPU_INT_PIN_CFG, MPU_BYPASS);
	e |= ak_mode(AK_16BIT_100HZ);
	return !e;
}

static void sample_compass(uint32_t now)
{
	if ((int32_t)(now - compass_due) < 0)
		return;
	compass_due = now + COMPASS_MS;
	uint8_t m[8], ag[14];
	if (rd(MPU_ADDR, MPU_ACCEL_XOUT_H, ag, sizeof ag)) {
		compass_errors++;
		return;
	}
	int16_t accel_x = be16(ag), accel_y = be16(ag + 2), accel_z = be16(ag + 4);
	int16_t gyro_x = be16(ag + 8), gyro_y = be16(ag + 10), gyro_z = be16(ag + 12);
	float accel[3] = { accel_y, accel_x, -(float)accel_z };
	float gyro[3] = { gyro_y * GYRO_TO_RADS, gyro_x * GYRO_TO_RADS, -gyro_z * GYRO_TO_RADS };
	float dt = (float)(now - compass_t) / 1000;
	compass_t = now;
	bool fresh = false;
	if (!rd(AK_ADDR, AK_ST1, m, sizeof m) && (m[0] & 1)) {
		int16_t hx = (int16_t)(m[1] | m[2] << 8), hy = (int16_t)(m[3] | m[4] << 8),
			hz = (int16_t)(m[5] | m[6] << 8);
		if (m[7] & AK_ST2_HOFL) {
			field_accuracy = compass_overflow(&compass);
		} else {
			float raw[3] = { -hx * asa[0] * AK_UT_PER_COUNT,
					 -hy * asa[1] * AK_UT_PER_COUNT,
					 hz * asa[2] * AK_UT_PER_COUNT };
			field_accuracy = compass_feed(&compass, raw, gyro,
						      (float)(now - field_t) / 1000, field);
			field_t = now;
			fresh = true;
		}
	}
	fusion_update(&fusion, accel, gyro, fresh ? field : NULL, fresh ? field_accuracy : 0, dt);
}

/* Both machines latch their pin until their output is read; SM2's pin
 * is not wired to anything here, but is let go too. */
static bool clear_latches(void)
{
	uint8_t junk;
	bool ok = !rd(ADDR, OUTS1, &junk, 1);
	rd(ADDR, OUTS2, &junk, 1);
	return ok;
}

static bool lis3dsh_init(void)
{
	if (board->hub_pins.ldo && regulator_enable(board->hub_pins.ldo, board->hub_pins.ldo_uv))
		log_printf("motion: l%u on not acknowledged\n", board->hub_pins.ldo);
	gpio_config(GPIO_IRQ, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	if (i2c_init(BUS, board->hub_pins.i2c.sda, board->hub_pins.i2c.scl,
		     board->hub_pins.i2c.func, BUS_HZ)) {
		log_printf("motion: no i2c\n");
		return false;
	}
	delay_ms(10);
	mpu_sleep();
	uint8_t id = 0;
	if (rd(ADDR, WHO_AM_I, &id, 1) || id != WHO_AM_I_ID) {
		log_printf("motion: lis3dsh not found (id %02x)\n", id);
		return false;
	}
	for (unsigned i = 0; i < ARRAY_SIZE(program); i++)
		if (wr(ADDR, program[i][0], program[i][1])) {
			log_printf("motion: lis3dsh setup failed at %02x\n", program[i][0]);
			return false;
		}
	clear_latches();
	gpio_irq_config(GPIO_IRQ, GPIO_IRQ_LEVEL_HIGH, pin_irq);
	wake_pin_set(MPM_PIN_IRQ, WAKE_PIN_HIGH);
	gpio_irq_enable(GPIO_IRQ);
	tilt_enabled = ready = true;
	log_printf("motion: lis3dsh wrist tilt on, int1 %u\n", gpio_get(GPIO_IRQ));
	return true;
}

/* The pin's status stays set after the line has dropped again, which
 * would raise the interrupt a second time. */
static void rearm(void)
{
	if (!tilt_enabled)
		return;
	gpio_irq_ack(GPIO_IRQ);
	gpio_irq_enable(GPIO_IRQ);
}

/* A latch that cannot be read stays high, so the pin is left masked and
 * tried again next pass; after a few tries, tilt wakes are off until the
 * screen next sleeps. A tilt without a sample is not taken. */
#define CLEAR_TRIES 5

static void lis3dsh_poll(void)
{
	if (compass_up)
		sample_compass(time_ms());
	if (!ready || !pending)
		return;
	pending = false;
	uint8_t stat = 0;
	int16_t v[3] = { 0, 0, 0 };
	rd(ADDR, STAT, &stat, 1);
	bool got = sample(v);
	if (!clear_latches()) {
		if (++clear_fails < CLEAR_TRIES) {
			pending = true;
			return;
		}
		log_printf("motion: tilt latch not cleared, tilt wakes off\n");
		clear_fails = 0;
		wake_pin_set(MPM_PIN_IRQ, WAKE_PIN_OFF);
		tilt_enabled = false;
		return;
	}
	clear_fails = 0;
	if (!got) {
		log_printf("motion: tilt without a sample, dropped\n");
		rearm();
		return;
	}
	if (v[2] < 0) {
		dropped++;
	} else {
		tilts++;
		tilted = true;
	}
	log_printf("motion: tilt, stat %02x, %d %d %d%s\n", stat, v[0], v[1], v[2],
		   v[2] < 0 ? ", facing down" : "");
	rearm();
}

static bool lis3dsh_can_power_collapse(void)
{
	return !pending;
}

static bool lis3dsh_tilted(void)
{
	bool t = tilted;
	tilted = false;
	return t;
}

/* Off while the screen is on; a tilt latched before that is let go. */
static bool lis3dsh_tilt_set_enabled(bool enabled)
{
	if (!ready)
		return false;
	if (enabled == tilt_enabled)
		return true;
	if (!enabled) {
		gpio_irq_disable(GPIO_IRQ);
		wake_pin_set(MPM_PIN_IRQ, WAKE_PIN_OFF);
		if (wr(ADDR, CTRL_REG3, INT_OFF))
			return false;
		clear_latches();
		pending = false;
		tilt_enabled = false;
		return true;
	}
	clear_latches();
	if (wr(ADDR, CTRL_REG3, INT_ON))
		return false;
	tilt_enabled = true;
	gpio_irq_ack(GPIO_IRQ);
	wake_pin_set(MPM_PIN_IRQ, WAKE_PIN_HIGH);
	gpio_irq_enable(GPIO_IRQ);
	return true;
}

static void lis3dsh_accel_set_enabled(bool enabled)
{
	accel_wanted = enabled && ready;
}

static bool lis3dsh_accel(int16_t v[3])
{
	uint32_t now = time_ms();
	if (!accel_wanted || now - accel_t < ACCEL_MS)
		return false;
	accel_t = now;
	return sample(v);
}

static void lis3dsh_compass_set_enabled(bool enabled)
{
	if (!ak_ready || enabled == compass_wanted)
		return;
	compass_wanted = enabled;
	if (enabled) {
		if (!compass_ready) {
			compass_init(&compass);
			compass.uncorrected = true;
			compass_ready = true;
		} else {
			compass_restart(&compass);
		}
		fusion_init(&fusion);
		field_accuracy = -1;
		compass_due = compass_t = field_t = time_ms();
	}
	compass_up = compass_power(enabled) && enabled;
	if (enabled && !compass_up) {
		log_printf("motion: compass not started\n");
		compass_power(false);
	}
}

static int lis3dsh_heading(float *degrees)
{
	float out[3];
	if (!compass_up || field_accuracy < 0 || time_ms() - field_t > FIELD_STALE_MS ||
	    !fusion_angles(&fusion, out))
		return -1;
	*degrees = out[0];
	return field_accuracy;
}

static void lis3dsh_status(say_fn say)
{
	int16_t v[3] = { 0, 0, 0 };
	bool got = ready && sample(v);
	say("motion: lis3dsh %s, tilt %s, %lu tilts, %lu facing down, %lu irqs, %lu errors, mpu9250 pwr_mgmt_1 was %02x\n",
	    ready ? "ready" : "absent", tilt_enabled ? "on" : "off", tilts, dropped, irqs, errors,
	    mpu_was);
	if (got)
		say("motion: accel %d %d %d (16384 per g), int1 %u\n", v[0], v[1], v[2],
		    gpio_get(GPIO_IRQ));
	say("motion: ak8963 %s, compass %s, accuracy %d, %u bins, %lu jumps, %lu errors\n",
	    ak_ready ? "ready" : "absent", compass_up ? "on" : "off", field_accuracy,
	    compass_ready ? compass_count_bins(&compass) : 0, compass.jumps, compass_errors);
}

const struct hub_driver hub_lis3dsh = {
	.init = lis3dsh_init,
	.poll = lis3dsh_poll,
	.take_tilt = lis3dsh_tilted,
	.tilt_set_enabled = lis3dsh_tilt_set_enabled,
	.can_power_collapse = lis3dsh_can_power_collapse,
	.accel_set_enabled = lis3dsh_accel_set_enabled,
	.take_accel = lis3dsh_accel,
	.status = lis3dsh_status,
	.compass_set_enabled = lis3dsh_compass_set_enabled,
	.get_heading = lis3dsh_heading,
};
