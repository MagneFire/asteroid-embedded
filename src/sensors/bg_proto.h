/* BG (BlackGhost) is Qualcomm's name for the QCC1110 coprocessor. */
/* What the AP and hoki's BG coprocessor tell each other, no hardware
 * involved. Both of the BG's FIFOs carry whole 32-bit words, so a frame is
 * a header word and its payload padded with zeros to the next word. Both
 * ends are little-endian and lay the payloads out as these structs. */
#ifndef BG_PROTO_H
#define BG_PROTO_H
#include <stdbool.h>
#include <stdint.h>

#define BG_PROTO_VERSION     1
#define BG_FIFO_WORDS        256
#define BG_PAYLOAD_MAX       128
#define BG_FRAME_WORDS_MAX   (1 + BG_PAYLOAD_MAX / 4)
#define BG_RAW_WRITE_MAX     16
#define BG_RAW_READ_MAX      32
#define BG_IMU_CONFIG_CHUNK  64
#define BG_IMU_CONFIG_LENGTH 4084
#define BG_OTS_MAX           16
#define BG_NAME_MAX          16

/* A crash puts the exception's number and the address it came from in the
 * bits of the slave's status that are 0 otherwise. */
#define BG_CRASH_STATUS(exception, address) ((exception) << 20 | ((address) & 0xfffff))
#define BG_CRASH_EXCEPTION(status)          ((status) >> 20 & 0x3f)
#define BG_CRASH_ADDRESS(status)            ((status) & 0xfffff)

enum bg_type {
	/* From the AP. */
	BG_PING = 1, /* answered with BG_VERSION */
	BG_SET_SENSOR,
	BG_CROWN_CFG, /* starts the crown, which needs its calibration for that */
	BG_LIGHT_START,
	BG_RAW_I2C, /* both answered with BG_RAW_REPLY and the same seq */
	BG_RAW_SPI,
	BG_SLEEP_HINT,
	BG_IMU_CONFIG, /* the last chunk is answered with BG_VERSION */
	BG_LAST_COMMAND = BG_IMU_CONFIG,
	/* From the BG. */
	BG_VERSION = 0x81,
	BG_CROWN_DELTA,
	BG_ACCEL,
	BG_STEPS,
	BG_WRIST_TILT,
	BG_LIGHT,
	BG_MAG,
	BG_RAW_REPLY,
	BG_LOG, /* text without a terminator */
	BG_LAST_EVENT = BG_LOG
};

enum bg_sensor {
	BG_SENSOR_ACCEL,
	BG_SENSOR_STEPS,
	BG_SENSOR_TILT,
	BG_SENSOR_CROWN,
	BG_SENSOR_LIGHT,
	BG_SENSOR_MAG,
	BG_SENSORS
};

struct bg_header {
	uint8_t type, seq;
	uint16_t length; /* of the payload, without the padding */
};

struct bg_frame {
	struct bg_header header;

	union {
		uint8_t bytes[BG_PAYLOAD_MAX];
		uint32_t words[BG_PAYLOAD_MAX / 4];
	} payload;
};

struct bg_set_sensor {
	uint8_t sensor, enabled;
	uint16_t period_ms;
};

struct bg_crown_cfg {
	char ots[BG_OTS_MAX]; /* the factory's calibration as text, or empty */
};

struct bg_raw_request {
	uint8_t address; /* on I2C only */
	uint8_t reg, write_len, read_len;
	uint8_t data[BG_RAW_WRITE_MAX];
};

struct bg_sleep_hint {
	uint8_t asleep, reserved[3];
};

struct bg_imu_config {
	uint16_t offset, length;
	uint8_t data[BG_IMU_CONFIG_CHUNK];
};

struct bg_version {
	uint16_t protocol, imu_id; /* 0 without an answer */
	uint32_t present;          /* a bit for each enum bg_sensor */
	char name[BG_NAME_MAX];
};

struct bg_crown_delta {
	int32_t counts;
};

/* All axes are the device's: x right, y up, z out of the face. */
struct bg_accel {
	int16_t accel_mg[3];
	uint16_t reserved;
};

struct bg_steps {
	uint32_t steps; /* since the BG started */
	uint8_t walking, reserved[3];
};

struct bg_wrist_tilt {
	uint32_t count;
};

struct bg_light {
	int32_t lux; /* -1 without a reading */
};

struct bg_mag {
	int16_t field[3]; /* 0.15 uT */
	int16_t accel_mg[3];
	int16_t gyro[3]; /* 1/16.4 degree/s */
	uint8_t overflow, has_motion;
};

struct bg_raw_reply {
	int32_t error;
	uint8_t data[BG_RAW_READ_MAX];
};

_Static_assert(sizeof(struct bg_header) == 4 && sizeof(struct bg_set_sensor) == 4 &&
		       sizeof(struct bg_raw_request) == 20 && sizeof(struct bg_imu_config) == 68 &&
		       sizeof(struct bg_version) == 24 && sizeof(struct bg_accel) == 8 &&
		       sizeof(struct bg_steps) == 8 && sizeof(struct bg_mag) == 20 &&
		       sizeof(struct bg_raw_reply) == 36,
	       "BG payloads have the wrong size");

/* The words written, or -EINVAL for a payload that is too long. */
int bg_frame_encode(uint32_t words[BG_FRAME_WORDS_MAX], struct bg_header header,
		    const void *payload) __attribute__((warn_unused_result));

/* Puts frames together from the words as they come, whatever pieces they
 * come in. A word that cannot be a header is dropped and counted. */
struct bg_decoder {
	struct bg_frame frame;
	unsigned have, want;
	uint32_t dropped;
};

void bg_decoder_init(struct bg_decoder *decoder);
/* Whether decoder->frame is complete now. It stays until the next word. */
bool bg_decoder_feed(struct bg_decoder *decoder, uint32_t word) __attribute__((warn_unused_result));
/* A shorter payload than the reader knows reads as zeros past its end. */
void bg_frame_read(const struct bg_frame *frame, void *payload, unsigned size);
#endif
