/* rinato's sensor hub SPI protocol, all little endian, no hardware involved. */
#ifndef SSP_PROTO_H
#define SSP_PROTO_H
#include <stdbool.h>
#include <stdint.h>

#define SSP_HEADER 9
#define SSP_HEAD   4

#define SSP_AP_READ   0
#define SSP_AP_WRITE  1
#define SSP_HUB_WRITE 2
#define SSP_DIR_MASK  3

#define SSP_WHOAMI          0x0f
#define SSP_DEVICE_ID       0x55
#define SSP_SENSOR_ADD      0xa1
#define SSP_SENSOR_REMOVE   0xa2
#define SSP_CHANGE_DELAY    0xa4
#define SSP_LIBRARY_ADD     0xb1
#define SSP_LIBRARY_REMOVE  0xb2
#define SSP_LIBRARY_DATA    0xb8
#define SSP_SET_GYRO_CAL    0xcd
#define SSP_SET_ACCEL_CAL   0xce
#define SSP_AP_SHUTDOWN     0xd0
#define SSP_AP_WAKEUP       0xd1
#define SSP_AP_SLEEP        0xd2
#define SSP_AP_RESUME       0xd3
#define SSP_AP_SUSPEND      0xd4
#define SSP_SET_DUMPMODE    0xdb
#define SSP_DUMP_CHECK      0xdc
#define SSP_FIRMWARE_REV    0xf0
#define SSP_SENSOR_POSITION 0xf1
#define SSP_SENSOR_SCANNING 0xf4
#define SSP_MAG_MATRIX      0xfd

#define SSP_INST_LIBRARY   0x01
#define SSP_INST_DEBUG     0x03
#define SSP_INST_BIG       0x04
#define SSP_INST_TIME_SYNC 0x06
#define SSP_INST_RESET     0x07
#define SSP_INST_BYPASS    0x37

enum ssp_sensor {
	SSP_ACCEL = 0,
	SSP_GYRO = 1,
	SSP_HRM_RAW = 18,
	SSP_HRM_RAW_FAC = 19,
	SSP_HRM_LIB = 20
};

#define SSP_LIB_STEPS 3
/* One event, then off until it is added again. */
#define SSP_LIB_MOTION 8

#define SSP_ACCEL_PER_G 4096

#define SSP_SENSOR_PARAMS 9
#define SSP_BATCH_WAKE    2

struct ssp_event {
	uint8_t inst;
	uint8_t sensor;
	const uint8_t *data;
	unsigned len;
	uint32_t time_ms;
};

typedef void (*ssp_event_fn)(const struct ssp_event *event, void *ctx);

struct ssp_packet {
	uint8_t library;
	bool reply;
	const uint8_t *data;
	unsigned len;
};

typedef void (*ssp_packet_fn)(const struct ssp_packet *packet, void *ctx);

void ssp_header(uint8_t out[SSP_HEADER], uint8_t cmd, uint16_t length, uint16_t options);
void ssp_head(const uint8_t in[SSP_HEAD], uint16_t *options, uint16_t *length);
/* The hub expects a zero byte after data. */
unsigned ssp_instruction(uint8_t *out, uint8_t type, const uint8_t *data, unsigned len);
void ssp_sensor_params(uint8_t out[SSP_SENSOR_PARAMS], uint32_t delay_ms, uint32_t latency_ms,
		       uint8_t flags);
unsigned ssp_sample_size(uint8_t sensor);
unsigned ssp_parse(const uint8_t *data, unsigned len, ssp_event_fn fn, void *ctx);
void ssp_accel_mg(const uint8_t *data, int16_t accel[3]);

int ssp_hrm_bpm(const uint8_t *data);
/* A library event holds packets in a row, without a length for each. */
void ssp_lib_parse(const uint8_t *data, unsigned len, ssp_packet_fn handle, void *ctx);
/* The steps since the report before. */
uint32_t ssp_lib_steps(const struct ssp_packet *packet);
bool ssp_cal_parse(const uint8_t *data, unsigned len, int16_t accel[3]);
#endif
