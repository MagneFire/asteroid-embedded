/* narwhal's motion sensor without a hub: a TDK ICM-40604 on SPI, which
 * the modem's sensor firmware drives under stock. It has no step counter
 * or tilt detection of its own, only wake on motion, so only the
 * accelerometer runs, at 25 Hz in low power, and the gyro stays off. A
 * change of more than WOM_MG between two samples latches INT1 until
 * INT_STATUS2 is read; the line is an MPM wake pin, so it wakes the watch
 * from power collapse. The tilt is then dory's: the screen's top edge more
 * than 0.49 g up for 300 ms within the next TILT_WINDOW_MS, with the
 * screen facing up. Screen on, the interrupt is only on for steps, and
 * the output registers give the accelerometer for the nightstand turn.
 *
 * Steps are counted here, as on lenok: a motion starts a walk, the
 * accelerometer then fills the FIFO, drained into the pedometer when it
 * holds steps_wm bytes, on its watermark interrupt on INT1 as stock
 * does, until STILL_MS without a step. Wake on motion stays on for the
 * tilt; with the tilt off it is only on between walks.
 *
 * The barometer on the compass's bus is the BMP280's driver.
 *
 * The Compass app gets the AK09918 magnetometer on I2C1 with the
 * accelerometer, through the compass calibration and the orientation,
 * without the gyroscope.
 *
 * The registers are InvenSense's driver for the part in Android's sensor
 * hub; low power mode is the ICM-42600 family's, which that driver does
 * not use. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "sensors/hub.h"
#include "sensors/ak09918.h"
#include "sensors/compass.h"
#include "sensors/fusion.h"
#include "sensors/pedometer.h"
#include "sensors/bmp280.h"
#include "sched.h"

#define PINS   (board->hub_pins)
#define SPI_HZ 4000000
#define READ   0x80

#define DEVICE_CONFIG     0x11
#define INT_CONFIG        0x14
#define FIFO_CONFIG       0x16
#define ACCEL_DATA_X1     0x1f
#define INT_STATUS        0x2d
#define FIFO_COUNTH       0x2e
#define FIFO_DATA         0x30
#define SIGNAL_PATH_RESET 0x4b
#define INTF_CONFIG0      0x4c
#define PWR_MGMT0         0x4e
#define ACCEL_CONFIG0     0x50
#define ACCEL_WOM_X_THR   0x54
#define ACCEL_WOM_Y_THR   0x55
#define ACCEL_WOM_Z_THR   0x56
#define SMD_CONFIG        0x57
#define INT_STATUS2       0x59
#define FIFO_CONFIG1      0x5f
#define FIFO_CONFIG2      0x60
#define FIFO_CONFIG3      0x61
#define INT_CONFIG1       0x64
#define INT_SOURCE0       0x65
#define INT_SOURCE1       0x66
#define WHO_AM_I          0x75
#define WHO_AM_I_ID       0x32

#define SOFT_RESET 0x01
#define RESET_DONE 0x10
/* Sensor data big-endian as after reset, I2C off. */
#define INTF_SPI_ONLY 0x33
/* INT1 latched, push-pull, active high. */
#define INT1_LATCHED        0x07
#define INT_ASY_RST_DISABLE 0x10
#define ACCEL_LP            0x02
#define ACCEL_LN            0x03
#define FIFO_BYPASS         0x00
/* Stops when full, so what is in it stays whole packets. */
#define FIFO_STOP_FULL 0x80
/* Accelerometer and temperature: 8-byte packets, the watermark
 * interrupt again at each sample while the FIFO is past it. */
#define FIFO_ACCEL_TEMP 0x25
#define INT_FIFO_THS    0x04
#define INT_FIFO_FULL   0x02
#define FIFO_FLUSH      0x02
#define HEAD_EMPTY      0x80
#define HEAD_ACCEL      0x40
#define HEAD_GYRO       0x20
#define NO_SAMPLE       (-32768)
#define ACCEL_2G_25HZ   (3 << 5 | 10)
/* OR of the axes, each against the previous sample, wake on motion. */
#define WOM_ON  0x05
#define WOM_XYZ 0x07
/* Significant motion: two motions a short or a long time apart. */
#define WOM_PREV 0x04
#define SMD_INT  0x08
#define WOM_MG   160
#define WOM_THR  (256 * WOM_MG / 1000)

#define RESET_MS 100
#define POWER_US 200
#define ACCEL_MS 100
/* The power loop wakes for a busy hub every 50 ms, but a pass on the slow
 * clock asleep can take longer, so the 300 ms are timed, over at least
 * three samples. */
#define SAMPLE_MS      50
#define TILT_WINDOW_MS 1500
#define TILT_HOLD_MS   300
#define TILT_SAMPLES   3
#define TILT_UP        8028 /* 0.49 g at 16384 per g */

#define COMPASS_MS 20

/* 120 packets, 4.8 s at 25 Hz: the FIFO stops full at 1032 bytes, and
 * the rest is for a slow wake. */
#define STEPS_WM     960
#define STEPS_WM_MAX 1024
/* Only for an interrupt that did not come. */
#define FALLBACK_MS 10000
#define STILL_MS    10000
/* A second of samples past the watermark. */
#define LATE_BYTES 200
#define CHUNK      128
#define PER_G      16384

/* Device axes from the AK09918's, as measured on the watch with each
 * hour pointing north: x is minus chip Y, y minus chip X, z minus chip
 * Z. The vendor's registry has x and y inverted, after its own driver. */
static const struct {
	uint8_t from;
	int8_t sign;
} mag_axes[3] = { { 1, -1 }, { 0, -1 }, { 2, -1 } };

static uint8_t smd_mode, wom_src, wom_cfg;
static uint32_t smd_events;
static bool ready, tilt_enabled, wom_on, wom_retry, pin_on, tilted, accel_wanted, watching;
static bool compass_wanted, mag_set, compass_ready;
static struct compass compass;
static struct fusion fusion;
static float field[3];
static int field_accuracy = -1;
static uint32_t compass_t, field_t;
static int16_t mag_raw[3];
static volatile bool pending;
static unsigned up_samples;
static uint32_t watch_t, sample_t, up_t, tilts, dropped, wakes, irqs, errors, accel_t;
static bool steps_wanted = true, steps_lp = true, stepping, pedo_fresh;
static struct pedometer pedo;
static struct sched_task drain_task;
static uint16_t steps_wm = STEPS_WM, max_bytes;
static uint32_t drain_t, still_t, pedo_t, walks, batches, overflows, bad_packets, fifo_samples;
static uint32_t fifo_irqs, timer_drains, late;

static int xfer(const uint8_t *tx, uint8_t *rx, unsigned n)
{
	gpio_set(PINS.cs, 0);
	int ret = spi_xfer(PINS.spi, tx, rx, n);
	gpio_set(PINS.cs, 1);
	if (ret)
		errors++;
	return ret;
}

static int rd(uint8_t reg, uint8_t *v, unsigned n)
{
	uint8_t tx[8] = { (uint8_t)(reg | READ) }, rx[8];
	if (n > sizeof rx - 1)
		return -EINVAL;
	int ret = xfer(tx, rx, n + 1);
	if (!ret)
		for (unsigned i = 0; i < n; i++)
			v[i] = rx[i + 1];
	return ret;
}

static int wr(uint8_t reg, uint8_t v)
{
	uint8_t tx[2] = { reg, v };
	return xfer(tx, NULL, 2);
}

/* Device axes from the chip's, as measured on the watch: x is chip Y, y is
 * chip X, z is minus chip Z. The vendor's registry has them as is, after
 * its own driver, which we do not have. */
static void axes(const uint8_t b[6], int16_t v[3])
{
	int16_t cx = (int16_t)(b[0] << 8 | b[1]), cy = (int16_t)(b[2] << 8 | b[3]),
		cz = (int16_t)(b[4] << 8 | b[5]);
	v[0] = cy;
	v[1] = cx;
	v[2] = (int16_t)(cz == INT16_MIN ? INT16_MAX : -cz);
}

static bool sample(int16_t v[3])
{
	uint8_t b[6];
	if (rd(ACCEL_DATA_X1, b, 6))
		return false;
	axes(b, v);
	return true;
}

static void pin_irq(unsigned pin)
{
	irqs++;
	gpio_irq_disable(PINS.irq);
	pending = true;
}

/* Only for the wake: the drain is in the poll after it. */
static bool drain_run(uint32_t now)
{
	return false;
}

static const uint8_t setup[][2] = {
	{ INTF_CONFIG0, INTF_SPI_ONLY },      { INT_CONFIG, INT1_LATCHED },
	{ INT_CONFIG1, INT_ASY_RST_DISABLE }, { ACCEL_CONFIG0, ACCEL_2G_25HZ },
	{ ACCEL_WOM_X_THR, WOM_THR },         { ACCEL_WOM_Y_THR, WOM_THR },
	{ ACCEL_WOM_Z_THR, WOM_THR },         { PWR_MGMT0, ACCEL_LP },
};

static bool icm40604_init(void)
{
	gpio_set(PINS.cs, 1);
	gpio_config(PINS.cs, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	gpio_config(PINS.irq, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	const uint8_t spi_pins[3] = { PINS.gpio, PINS.gpio + 1, PINS.gpio + 3 };
	if (spi_init(PINS.spi, spi_pins, PINS.func, 3, SPI_HZ)) {
		log_printf("motion: no spi\n");
		return false;
	}
	uint8_t id = 0, st = 0;
	if (rd(WHO_AM_I, &id, 1) || id != WHO_AM_I_ID) {
		log_printf("motion: icm40604 not found (id %02x)\n", id);
		return false;
	}
	/* The vendor's sensor firmware may have left it running. */
	wr(DEVICE_CONFIG, SOFT_RESET);
	delay_ms(RESET_MS);
	if (rd(INT_STATUS, &st, 1) || !(st & RESET_DONE))
		log_printf("motion: icm40604 reset not done (%02x)\n", st);
	for (unsigned i = 0; i < ARRAY_SIZE(setup); i++)
		if (wr(setup[i][0], setup[i][1])) {
			log_printf("motion: icm40604 setup failed at %02x\n", setup[i][0]);
			return false;
		}
	delay_us(POWER_US);
	wom_src = WOM_XYZ;
	wom_cfg = WOM_ON;
	if (wr(SMD_CONFIG, WOM_ON) || wr(INT_SOURCE1, WOM_XYZ)) {
		log_printf("motion: icm40604 wake on motion not set\n");
		return false;
	}
	rd(INT_STATUS2, &st, 1);
	gpio_irq_config(PINS.irq, GPIO_IRQ_LEVEL_HIGH, pin_irq);
	wake_pin_set(PINS.mpm, WAKE_PIN_HIGH);
	gpio_irq_enable(PINS.irq);
	pedometer_init(&pedo);
	drain_task.name = "motion steps";
	drain_task.run = drain_run;
	sched_add(&drain_task);
	tilt_enabled = wom_on = pin_on = ready = true;
	log_printf("motion: icm40604 tilt on, int1 %u\n", gpio_get(PINS.irq));
	return true;
}

/* The pin's status stays set after the line has dropped again, which
 * would raise the interrupt a second time. */
static void rearm(void)
{
	uint8_t junk;
	rd(INT_STATUS2, &junk, 1);
	if (!pin_on)
		return;
	gpio_irq_ack(PINS.irq);
	gpio_irq_enable(PINS.irq);
}

/* INT1 for wake on motion and for the FIFO's watermark during a walk. */
static void pin_apply(void)
{
	bool on = wom_on || stepping;
	if (on == pin_on)
		return;
	pin_on = on;
	if (on) {
		gpio_irq_ack(PINS.irq);
		wake_pin_set(PINS.mpm, WAKE_PIN_HIGH);
		gpio_irq_enable(PINS.irq);
	} else {
		gpio_irq_disable(PINS.irq);
		wake_pin_set(PINS.mpm, WAKE_PIN_OFF);
		pending = false;
	}
}

/* Wake on motion for the tilt, and for steps between walks: with the
 * tilt off and smd_mode set, only significant motion starts a walk. */
static bool wom_apply(void)
{
	bool on = ready && (tilt_enabled || (steps_wanted && !stepping));
	uint8_t src = smd_mode && !tilt_enabled ? SMD_INT : WOM_XYZ;
	uint8_t cfg = !on ? 0 : src == SMD_INT ? WOM_PREV | smd_mode : WOM_ON;
	uint8_t junk;
	/* Off in SMD_CONFIG too, as the vendor does, before another mode. */
	wom_retry = false;
	if (on != wom_on || cfg != wom_cfg) {
		if (wom_on && (wr(INT_SOURCE1, 0) || wr(SMD_CONFIG, 0))) {
			wom_retry = true;
			return false;
		}
		wom_on = false;
		wom_cfg = 0;
		wom_src = 0;
		watching = false;
		rd(INT_STATUS2, &junk, 1);
		if (on && (wr(SMD_CONFIG, cfg) || wr(INT_SOURCE1, src))) {
			wom_retry = true;
			pin_apply();
			return false;
		}
		wom_on = on;
		wom_cfg = cfg;
		wom_src = on ? src : 0;
	}
	pin_apply();
	return true;
}

/* A packet that is not the accelerometer's alone means the FIFO is not
 * as set up: it is emptied and counted. */
static void drain(uint32_t now)
{
	static uint8_t tx_buf[CHUNK + 1], rx_buf[CHUNK + 1];
	uint8_t c[2];
	if (rd(FIFO_COUNTH, c, 2))
		return;
	unsigned bytes = (unsigned)(c[0] << 8 | c[1]);
	if (bytes > max_bytes)
		max_bytes = (uint16_t)bytes;
	late += bytes > (unsigned)steps_wm + LATE_BYTES;
	if (pedo_fresh) {
		pedometer_gap(&pedo, now - pedo_t);
		pedo_fresh = false;
	}
	pedo_t = now;
	tx_buf[0] = FIFO_DATA | READ;
	for (unsigned done = 0; bytes - done >= 8;) {
		unsigned n = bytes - done < CHUNK ? bytes - done : CHUNK;
		n -= n % 8;
		if (xfer(tx_buf, rx_buf, n + 1))
			return;
		done += n;
		for (unsigned k = 0; k < n; k += 8) {
			const uint8_t *b = rx_buf + 1 + k;
			if ((b[0] & (HEAD_EMPTY | HEAD_ACCEL | HEAD_GYRO)) != HEAD_ACCEL) {
				bad_packets++;
				wr(SIGNAL_PATH_RESET, FIFO_FLUSH);
				pedo_fresh = true;
				return;
			}
			if ((int16_t)(b[1] << 8 | b[2]) == NO_SAMPLE)
				continue;
			int16_t v[3], mg[3];
			axes(b + 1, v);
			for (int i = 0; i < 3; i++)
				mg[i] = (int16_t)(v[i] * 1000 / PER_G);
			fifo_samples++;
			/* 25 Hz is the pedometer's own rate. */
			pedometer_feed(&pedo, mg);
		}
	}
}

/* With a watermark or full status let go, which the next walk would
 * take as its own. */
static void fifo_off(void)
{
	uint8_t junk;
	wr(INT_SOURCE0, 0);
	wr(FIFO_CONFIG1, 0);
	wr(FIFO_CONFIG, FIFO_BYPASS);
	rd(INT_STATUS, &junk, 1);
}

/* A motion during a walk does not keep it going: only steps do. */
static void walk_start(uint32_t now)
{
	if (stepping)
		return;
	still_t = now;
	if (wr(FIFO_CONFIG2, (uint8_t)steps_wm) || wr(FIFO_CONFIG3, (uint8_t)(steps_wm >> 8)) ||
	    wr(FIFO_CONFIG, FIFO_STOP_FULL) || wr(FIFO_CONFIG1, FIFO_ACCEL_TEMP) ||
	    wr(INT_SOURCE0, INT_FIFO_THS | INT_FIFO_FULL) ||
	    (!steps_lp && wr(PWR_MGMT0, ACCEL_LN))) {
		fifo_off();
		return;
	}
	if (!steps_lp)
		delay_us(POWER_US);
	walks++;
	stepping = pedo_fresh = true;
	drain_t = now;
	sched_after(&drain_task, now, FALLBACK_MS);
	wom_apply();
}

static void walk_end(uint32_t now, bool drain_first)
{
	if (drain_first)
		drain(now);
	fifo_off();
	if (!steps_lp && !wr(PWR_MGMT0, ACCEL_LP))
		delay_us(POWER_US);
	stepping = false;
	sched_cancel(&drain_task);
	wom_apply();
}

static void steps_drain(uint32_t now)
{
	uint32_t steps = pedo.steps;
	drain_t = now;
	sched_after(&drain_task, now, FALLBACK_MS);
	drain(now);
	batches++;
	if (pedo.steps != steps || pedo.counting)
		still_t = now;
	else if (now - still_t >= STILL_MS)
		walk_end(now, false);
}

/* Stopped full: samples were lost after these. */
static void fifo_irq(uint32_t now, uint8_t st)
{
	fifo_irqs++;
	steps_drain(now);
	if (st & INT_FIFO_FULL) {
		overflows++;
		pedo_fresh = true;
	}
}

/* The field into the calibration every COMPASS_MS, and with the
 * accelerometer into the orientation; a field out of range is left
 * out. */
static void compass_poll(uint32_t now)
{
	if (!compass_wanted)
		return;
	if (!mag_set)
		mag_set = ak09918_set_period(COMPASS_MS);
	if (now - compass_t < COMPASS_MS)
		return;
	float dt = (float)(now - compass_t) / 1000;
	compass_t = now;
	int16_t c[3], v[3];
	int got = ak09918_read(c);
	if (got == AK09918_OK) {
		memcpy(mag_raw, c, sizeof c);
		float raw[3];
		for (int i = 0; i < 3; i++)
			raw[i] = (float)(mag_axes[i].sign * c[mag_axes[i].from]) *
				 AK09918_UT_PER_COUNT;
		field_accuracy =
			compass_feed(&compass, raw, NULL, (float)(now - field_t) / 1000, field);
		field_t = now;
	} else if (got == AK09918_OVERFLOW) {
		field_accuracy = compass_overflow(&compass);
	}
	if (sample(v)) {
		float a[3] = { v[0], v[1], v[2] };
		bool fresh = got == AK09918_OK;
		fusion_update(&fusion, a, NULL, fresh ? field : NULL, fresh ? field_accuracy : 0,
			      dt);
	}
}

/* A motion starts a look at the next samples, with the pin masked; a
 * latch that cannot be read is tried again next pass. */
static void icm40604_poll(void)
{
	if (!ready)
		return;
	uint32_t now = time_ms();
	compass_poll(now);
	if (wom_retry)
		wom_apply();
	if (stepping && (int32_t)(now - drain_t) >= FALLBACK_MS) {
		timer_drains++;
		steps_drain(now);
	}
	if (pending) {
		uint8_t st, st2;
		if (rd(INT_STATUS, &st, 1))
			return;
		/* SMD latches the WOM bits too; the route set when they latched counts. */
		uint8_t src = wom_on ? wom_src : 0;
		/* Drained first, so a motion during the drain is in st2. */
		if (stepping && (st & (INT_FIFO_THS | INT_FIFO_FULL)))
			fifo_irq(now, st);
		if (rd(INT_STATUS2, &st2, 1))
			return;
		pending = false;
		smd_events += (st2 & SMD_INT) != 0;
		if (!(st2 & src)) {
			rearm();
			return;
		}
		wakes++;
		if (steps_wanted)
			walk_start(now);
		if (!tilt_enabled) {
			rearm();
			return;
		}
		watching = true;
		watch_t = now;
		sample_t = now - SAMPLE_MS;
		up_samples = 0;
	}
	if (!watching || now - sample_t < SAMPLE_MS)
		return;
	sample_t = now;
	/* The pin is masked for the look, longer than the FIFO has room. */
	uint8_t st;
	if (stepping && !rd(INT_STATUS, &st, 1) && (st & (INT_FIFO_THS | INT_FIFO_FULL)))
		fifo_irq(now, st);
	int16_t v[3];
	if (sample(v)) {
		bool up = v[1] >= TILT_UP;
		up_samples = up && v[2] >= 0 ? up_samples + 1 : 0;
		if (up_samples == 1)
			up_t = now;
		if (up && v[2] < 0)
			dropped++;
		if (up_samples >= TILT_SAMPLES && now - up_t >= TILT_HOLD_MS) {
			tilts++;
			tilted = true;
			log_printf("motion: tilt, %d %d %d\n", v[0], v[1], v[2]);
		}
	}
	if (tilted || now - watch_t >= TILT_WINDOW_MS) {
		watching = false;
		rearm();
	}
}

static void icm40604_compass_set_enabled(bool enabled)
{
	if (enabled == compass_wanted || !ready)
		return;
	compass_wanted = enabled;
	if (enabled) {
		/* The calibration is kept from one use to the next. */
		if (!compass_ready) {
			compass_init(&compass);
			compass.uncorrected = true;
			compass_ready = true;
		} else {
			compass_restart(&compass);
		}
		fusion_init(&fusion);
		field_accuracy = -1;
		compass_t = field_t = time_ms();
		mag_set = ak09918_set_period(COMPASS_MS);
	} else {
		mag_set = false;
		ak09918_set_period(0);
	}
}

static int icm40604_heading(float *degrees)
{
	float out[3];
	if (!compass_wanted || field_accuracy < 0 || !fusion_angles(&fusion, out))
		return -1;
	*degrees = out[0];
	return field_accuracy;
}

static bool icm40604_can_power_collapse(void)
{
	return !pending && !watching;
}

static bool icm40604_tilted(void)
{
	bool t = tilted;
	tilted = false;
	return t;
}

/* Off while the screen is on; a motion latched before that is let go. */
static bool icm40604_tilt_set_enabled(bool enabled)
{
	if (!ready)
		return false;
	if (enabled == tilt_enabled)
		return true;
	/* A look cut short leaves the pin masked, also when the FIFO keeps
	 * it in use. */
	bool looking = watching && !enabled;
	tilt_enabled = enabled;
	if (!enabled)
		watching = false;
	bool ok = wom_apply();
	if (looking)
		rearm();
	return ok;
}

static void icm40604_accel_set_enabled(bool enabled)
{
	accel_wanted = enabled && ready;
}

static bool icm40604_accel(int16_t v[3])
{
	uint32_t now = time_ms();
	if (!accel_wanted || now - accel_t < ACCEL_MS)
		return false;
	accel_t = now;
	return sample(v);
}

static uint32_t icm40604_steps(void)
{
	return ready ? pedo.steps : HUB_NONE;
}

static bool icm40604_walking(void)
{
	return stepping;
}

static void icm40604_power_down(bool down)
{
	if (!ready)
		return;
	steps_wanted = !down;
	if (down && stepping)
		walk_end(time_ms(), true);
	wom_apply();
}

/* steps_lp 0 runs the accelerometer in low noise mode while walking, for
 * a FIFO that does not fill in low power; steps_threshold is the
 * pedometer's, in mg; steps_wm the FIFO's watermark in bytes, from the
 * next walk. */
static int icm40604_option(const char *name, uint32_t v)
{
	if (!strcmp(name, "steps_lp")) {
		if (ready && stepping)
			walk_end(time_ms(), true);
		steps_lp = v;
		return 0;
	}
	if (!strcmp(name, "steps_threshold")) {
		pedo.threshold_mg = (uint16_t)v;
		return 0;
	}
	/* 0 plain wake on motion, 2 short, 3 long significant motion. */
	if (!strcmp(name, "smd")) {
		if (v == 1 || v > 3)
			return -EINVAL;
		smd_mode = (uint8_t)v;
		return !ready || wom_apply() ? 0 : -EIO;
	}
	if (!strcmp(name, "steps_wm")) {
		if (v < 64 || v > STEPS_WM_MAX)
			return -EINVAL;
		if (ready && stepping)
			walk_end(time_ms(), true);
		steps_wm = (uint16_t)(v - v % 8);
		return 0;
	}
	return -EINVAL;
}

static void icm40604_status(say_fn say)
{
	int16_t v[3] = { 0, 0, 0 };
	uint8_t pwr = 0;
	bool got = ready && !rd(PWR_MGMT0, &pwr, 1) && sample(v);
	say("motion: icm40604 %s, tilt %s, %lu motion wakes, %lu tilts, %lu up facing down, %lu irqs, %lu errors\n",
	    ready ? "ready" : "absent", tilt_enabled ? "on" : "off", wakes, tilts, dropped, irqs,
	    errors);
	if (got)
		say("motion: accel %d %d %d (16384 per g), pwr_mgmt0 %02x, int1 %u\n", v[0], v[1],
		    v[2], pwr, gpio_get(PINS.irq));
	say("motion: steps %s, %s, %s; %lu walks, %lu batches (%lu on the watermark, %lu on the timer, %lu late, "
	    "%lu overflows, %lu bad packets), %lu samples, %lu steps, %lu rejected, threshold %u mg\n",
	    steps_wanted ? "on" : "off", stepping ? "walking" : "still",
	    steps_lp ? "low power" : "low noise", walks, batches, fifo_irqs, timer_drains, late,
	    overflows, bad_packets, fifo_samples, pedo.steps, pedo.rejected, pedo.threshold_mg);
	say("motion: fifo watermark %u bytes, most seen %u\n", steps_wm, max_bytes);
	uint8_t smd = 0, src = 0;
	if (ready && !rd(SMD_CONFIG, &smd, 1) && !rd(INT_SOURCE1, &src, 1))
		say("motion: smd mode %u, smd_config %02x, int_source1 %02x, %lu smd events\n",
		    smd_mode, smd, src, smd_events);
	ak09918_status(say);
	bmp280_status(say);
	float a[3] = { -1, 0, 0 };
	if (compass_wanted) {
		fusion_angles(&fusion, a);
		say("compass: heading %d, pitch %d, roll %d, accuracy %d, %u bins, chip %d %d %d, field %d %d %d uT\n",
		    (int)a[0], (int)a[1], (int)a[2], field_accuracy, compass_count_bins(&compass),
		    mag_raw[0], mag_raw[1], mag_raw[2], (int)field[0], (int)field[1],
		    (int)field[2]);
	}
}

const struct hub_driver hub_icm40604 = {
	.init = icm40604_init,
	.poll = icm40604_poll,
	.take_tilt = icm40604_tilted,
	.tilt_set_enabled = icm40604_tilt_set_enabled,
	.can_power_collapse = icm40604_can_power_collapse,
	.accel_set_enabled = icm40604_accel_set_enabled,
	.take_accel = icm40604_accel,
	.status = icm40604_status,
	.compass_set_enabled = icm40604_compass_set_enabled,
	.get_heading = icm40604_heading,
	.get_steps = icm40604_steps,
	.is_walking = icm40604_walking,
	.power_down = icm40604_power_down,
	.option = icm40604_option,
	.pressure_start = bmp280_start,
	.take_pressure = bmp280_read,
};
