/* The BMP280 sleeps between forced conversions, pressure oversampled
 * four times and temperature once, at most 13.3 ms each. */
#include "asteroid.h"
#include "sensors/bmp280.h"

#define I2C  (&board->mag_i2c)
#define BUS  (I2C->bus)
#define ADDR 0x76
/* narwhal's bus runs at 100 kHz in the vendor's tree. */
#define BUS_HZ 100000

#define CALIB         0x88
#define ID_REG        0xd0
#define STATUS        0xf3
#define CTRL_MEAS     0xf4
#define CONFIG        0xf5
#define DATA          0xf7
#define ID            0x58
#define MEASURING     0x08
#define FORCED_T1_P4  (1 << 5 | 3 << 2 | 1)
#define CONVERSION_MS 14

static bool checked, present, started;
static struct bmp280_calib calib;
static uint32_t start_t, reads, errors, misses;
static int32_t last;

void bmp280_calib_parse(const uint8_t b[24], struct bmp280_calib *c)
{
	uint16_t v[12];
	for (int i = 0; i < 12; i++)
		v[i] = (uint16_t)(b[2 * i] | b[2 * i + 1] << 8);
	c->t1 = v[0];
	c->t2 = (int16_t)v[1];
	c->t3 = (int16_t)v[2];
	c->p1 = v[3];
	c->p2 = (int16_t)v[4];
	c->p3 = (int16_t)v[5];
	c->p4 = (int16_t)v[6];
	c->p5 = (int16_t)v[7];
	c->p6 = (int16_t)v[8];
	c->p7 = (int16_t)v[9];
	c->p8 = (int16_t)v[10];
	c->p9 = (int16_t)v[11];
}

uint32_t bmp280_compensate(const struct bmp280_calib *c, int32_t adc_t, int32_t adc_p)
{
	int32_t t1 = ((adc_t >> 3) - ((int32_t)c->t1 << 1)) * c->t2 >> 11;
	int32_t d = (adc_t >> 4) - (int32_t)c->t1;
	int32_t t2 = ((d * d) >> 12) * c->t3 >> 14;
	int64_t var1 = (int64_t)(t1 + t2) - 128000;
	int64_t var2 = var1 * var1 * c->p6;
	var2 += (var1 * c->p5) * (1ll << 17);
	var2 += (int64_t)c->p4 * (1ll << 35);
	var1 = ((var1 * var1 * c->p3) >> 8) + (var1 * c->p2) * (1ll << 12);
	var1 = ((1ll << 47) + var1) * c->p1 >> 33;
	if (!var1)
		return 0;
	int64_t p = 1048576 - adc_p;
	p = ((p * (1ll << 31)) - var2) * 3125 / var1;
	var1 = ((int64_t)c->p9 * (p >> 13) * (p >> 13)) >> 25;
	var2 = ((int64_t)c->p8 * p) >> 19;
	return (uint32_t)(((p + var1 + var2) >> 8) + (int64_t)c->p7 * 16);
}

static int rd(uint8_t reg, uint8_t *v, unsigned n)
{
	int ret = i2c_xfer(BUS, ADDR, &reg, 1, v, n);
	errors += ret != 0;
	return ret;
}

static bool probe(void)
{
	uint8_t id = 0, b[24];
	int ret = i2c_init(BUS, I2C->sda, I2C->scl, I2C->func, BUS_HZ);
	if (!ret)
		ret = i2c_xfer(BUS, ADDR, (const uint8_t[]){ ID_REG }, 1, &id, 1);
	if (!ret && id == ID)
		ret = i2c_xfer(BUS, ADDR, (const uint8_t[]){ CALIB }, 1, b, sizeof b);
	if (ret) {
		if (!misses++)
			log_printf("barometer: no answer (%d)\n", ret);
		return false;
	}
	/* The filter another OS may have left on would lag readings 15 s
	 * apart; CONFIG is taken only in sleep mode, so it is read back and
	 * the probe done again on the next start if it did not take. */
	uint8_t config = 0;
	if (id == ID &&
	    (i2c_xfer(BUS, ADDR, (const uint8_t[]){ CTRL_MEAS, 0 }, 2, NULL, 0) ||
	     i2c_xfer(BUS, ADDR, (const uint8_t[]){ CONFIG, 0 }, 2, NULL, 0) ||
	     i2c_xfer(BUS, ADDR, (const uint8_t[]){ CONFIG }, 1, &config, 1) || config)) {
		errors++;
		return false;
	}
	checked = true;
	present = id == ID;
	if (present)
		bmp280_calib_parse(b, &calib);
	log_printf("barometer: %s (id %02x)\n", present ? "BMP280" : "no BMP280", id);
	return present;
}

bool bmp280_start(void)
{
	if (!checked && !probe())
		return false;
	uint8_t w[2] = { CTRL_MEAS, FORCED_T1_P4 };
	if (!present || i2c_xfer(BUS, ADDR, w, 2, NULL, 0)) {
		errors += present;
		return false;
	}
	started = true;
	start_t = time_ms();
	return true;
}

bool bmp280_read(int32_t *pressure)
{
	uint8_t st = 0, b[6];
	if (!started || time_ms() - start_t < CONVERSION_MS || rd(STATUS, &st, 1) ||
	    (st & MEASURING))
		return false;
	if (rd(DATA, b, sizeof b))
		return false;
	started = false;
	int32_t adc_p = (int32_t)(b[0] << 12 | b[1] << 4 | b[2] >> 4);
	int32_t adc_t = (int32_t)(b[3] << 12 | b[4] << 4 | b[5] >> 4);
	uint32_t p = bmp280_compensate(&calib, adc_t, adc_p);
	if (!p) {
		errors++;
		return false;
	}
	reads++;
	/* 1/256 Pa to 1/4096 hPa. */
	last = (int32_t)((uint64_t)p * 4 / 25);
	*pressure = last;
	return true;
}

void bmp280_status(say_fn say)
{
	if (checked || misses)
		say("barometer: %s, %lu reads, last %ld.%02ld hPa, %lu errors, %lu unanswered\n",
		    !checked ? "not answering" :
		    present  ? "BMP280" :
			       "absent",
		    reads, (long)(last / 4096), (long)(last % 4096 * 100 / 4096), errors, misses);
}
