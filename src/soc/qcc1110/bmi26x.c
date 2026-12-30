#include <string.h>
#include "asteroid.h"
#include "lib/bytes.h"
#include "sensors/bg_proto.h"
#include "bmi26x.h"

#define REG_CHIP_ID     0x00
#define REG_STATUS      0x03
#define REG_ACCEL_DATA  0x0c
#define REG_INTERNAL    0x21
#define REG_ACCEL_CONF  0x40
#define REG_ACCEL_RANGE 0x41
#define REG_GYRO_CONF   0x42
#define REG_GYRO_RANGE  0x43
#define REG_INT1_IO     0x53
#define REG_INT2_IO     0x54
#define REG_INT_DATA    0x58
#define REG_INIT_CTRL   0x59
#define REG_INIT_ADDR   0x5b
#define REG_INIT_DATA   0x5e
#define REG_POWER_CONF  0x7c
#define REG_POWER_CTRL  0x7d
#define READ            0x80

#define CHIP_ID         0x24
#define STATUS_ACCEL    BIT(7)
#define INTERNAL_MASK   0x0f
#define INTERNAL_OK     0x01
#define ACCEL_25HZ_AVG4 0x26
#define ACCEL_50HZ      0xa7
#define ACCEL_4G        0x01
#define GYRO_50HZ       0xa7
#define GYRO_2000DPS    0x00
#define INT_OUTPUT_HIGH 0x0a
#define INT_READY_BOTH  0x44
#define POWER_SAVE      0x01
#define POWER_GYRO      0x02
#define POWER_ACCEL     0x04
#define POWER_CONF_US   500
#define INIT_POLL_MS    10
#define INIT_POLLS      15
#define WRITE_MAX       BG_IMU_CONFIG_CHUNK
#define READ_MAX        BG_RAW_READ_MAX
/* For an interrupt that did not come. */
#define FALLBACK_MS 60

static uint8_t chip_id;
static bool ready;
static enum bmi26x_mode mode;
static unsigned config_at;
static uint32_t read_t;
static volatile bool pending;

/* The chip sends a byte of nothing before the first register. */
int bmi26x_read_reg(uint8_t reg, uint8_t *buf, unsigned length)
{
	uint8_t bytes[READ_MAX + 1];
	const uint8_t address = reg | READ;
	if (!length || length > READ_MAX)
		return -EINVAL;
	int ret = spi_write_read(&address, 1, bytes, length + 1);
	if (!ret)
		memcpy(buf, bytes + 1, length);
	return ret;
}

int bmi26x_write_reg(uint8_t reg, const uint8_t *data, unsigned length)
{
	uint8_t bytes[WRITE_MAX + 1];
	if (!length || length > WRITE_MAX)
		return -EINVAL;
	bytes[0] = reg & (uint8_t)~READ;
	memcpy(bytes + 1, data, length);
	return spi_write_read(bytes, length + 1, NULL, 0);
}

static int write_byte(uint8_t reg, uint8_t value)
{
	return bmi26x_write_reg(reg, &value, 1);
}

static void imu_irq(unsigned pad)
{
	gpio_irq_ack(pad);
	pending = true;
}

static bool is_configured(void)
{
	uint8_t internal = 0;
	return !bmi26x_read_reg(REG_INTERNAL, &internal, 1) &&
	       (internal & INTERNAL_MASK) == INTERNAL_OK;
}

static int set_up(void)
{
	static const uint8_t setup[][2] = {
		{ REG_ACCEL_RANGE, ACCEL_4G },    { REG_GYRO_CONF, GYRO_50HZ },
		{ REG_GYRO_RANGE, GYRO_2000DPS }, { REG_INT1_IO, INT_OUTPUT_HIGH },
		{ REG_INT2_IO, INT_OUTPUT_HIGH }, { REG_INT_DATA, INT_READY_BOTH },
	};
	int ret = write_byte(REG_POWER_CONF, 0);
	delay_us(POWER_CONF_US);
	for (unsigned i = 0; !ret && i < ARRAY_SIZE(setup); i++)
		ret = write_byte(setup[i][0], setup[i][1]);
	if (ret)
		return ret;
	ready = true;
	mode = BMI26X_MOTION;
	return bmi26x_set_mode(BMI26X_OFF);
}

int bmi26x_init(void)
{
	gpio_config(PAD_IMU_IRQ, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	gpio_irq_config(PAD_IMU_IRQ, GPIO_IRQ_EDGE_RISING, imu_irq);
	/* The first read only takes the chip from I2C to SPI. */
	int ret = bmi26x_read_reg(REG_CHIP_ID, &chip_id, 1);
	if (!ret)
		ret = bmi26x_read_reg(REG_CHIP_ID, &chip_id, 1);
	if (ret)
		return ret;
	if (chip_id != CHIP_ID)
		return -ENODEV;
	return is_configured() ? set_up() : 0;
}

uint8_t bmi26x_get_id(void)
{
	return chip_id;
}

bool bmi26x_is_ready(void)
{
	return ready;
}

static int finish_config(void)
{
	int ret = write_byte(REG_INIT_CTRL, 1);
	if (ret)
		return ret;
	for (unsigned i = 0; i < INIT_POLLS; i++) {
		delay_ms(INIT_POLL_MS);
		if (is_configured())
			return set_up();
	}
	return -ETIMEDOUT;
}

int bmi26x_load_config(unsigned offset, const uint8_t *data, unsigned length)
{
	if (chip_id != CHIP_ID)
		return -ENODEV;
	if (ready)
		return 0;
	int ret = 0;
	if (!offset) {
		ret = write_byte(REG_POWER_CONF, 0);
		delay_us(POWER_CONF_US);
		if (!ret)
			ret = write_byte(REG_INIT_CTRL, 0);
		config_at = 0;
	}
	if (offset != config_at || length > BG_IMU_CONFIG_LENGTH - offset || length % 2)
		return -EINVAL;
	/* In words: the low four bits, then the rest. */
	const uint8_t address[2] = { (uint8_t)(offset >> 1 & 0xf), (uint8_t)(offset >> 5) };
	if (!ret)
		ret = bmi26x_write_reg(REG_INIT_ADDR, address, sizeof address);
	if (!ret)
		ret = bmi26x_write_reg(REG_INIT_DATA, data, length);
	if (ret)
		return ret;
	config_at += length;
	return config_at == BG_IMU_CONFIG_LENGTH ? finish_config() : 0;
}

int bmi26x_set_mode(enum bmi26x_mode new_mode)
{
	if (!ready)
		return new_mode == BMI26X_OFF ? 0 : -ENODEV;
	if (new_mode == mode)
		return 0;
	gpio_irq_disable(PAD_IMU_IRQ);
	pending = false;
	/* Its registers cannot be set while it saves power. */
	int ret = write_byte(REG_POWER_CONF, 0);
	delay_us(POWER_CONF_US);
	if (!ret && new_mode != BMI26X_OFF)
		ret = write_byte(REG_ACCEL_CONF,
				 new_mode == BMI26X_MOTION ? ACCEL_50HZ : ACCEL_25HZ_AVG4);
	if (!ret)
		ret = write_byte(REG_POWER_CTRL, new_mode == BMI26X_OFF ? 0 :
						 new_mode == BMI26X_MOTION ?
									  POWER_ACCEL | POWER_GYRO :
									  POWER_ACCEL);
	if (!ret && new_mode != BMI26X_MOTION)
		ret = write_byte(REG_POWER_CONF, POWER_SAVE);
	if (ret)
		return ret;
	mode = new_mode;
	read_t = time_ms();
	if (mode != BMI26X_OFF) {
		gpio_irq_ack(PAD_IMU_IRQ);
		gpio_irq_enable(PAD_IMU_IRQ);
	}
	return 0;
}

/* Device x is the chip's y turned around, and device y its x. */
static void take_axes(int16_t out[3], const uint8_t *raw)
{
	int16_t chip_y = (int16_t)le16(raw + 2);
	out[0] = (int16_t)(chip_y == INT16_MIN ? INT16_MAX : -chip_y);
	out[1] = (int16_t)le16(raw);
	out[2] = (int16_t)le16(raw + 4);
}

bool bmi26x_take_sample(struct bmi26x_sample *sample)
{
	uint8_t status, raw[12];
	if (mode == BMI26X_OFF || (!pending && time_ms() - read_t < FALLBACK_MS))
		return false;
	pending = false;
	read_t = time_ms();
	if (bmi26x_read_reg(REG_STATUS, &status, 1) || !(status & STATUS_ACCEL) ||
	    bmi26x_read_reg(REG_ACCEL_DATA, raw, sizeof raw))
		return false;
	take_axes(sample->accel, raw);
	take_axes(sample->gyro, raw + 6);
	return true;
}
