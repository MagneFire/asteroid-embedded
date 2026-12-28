/* The framing of the Huawei Watch 2's sensor hub link, no hardware
 * involved. Every SPI transfer is a frame of XPRO_FRAME bytes, padded
 * with zeros: a direction byte, the start byte 0x5a, a big-endian length
 * of what follows up to the CRC, a control byte, then the service and
 * command and the payload, and a CRC-16/XMODEM, big endian, of
 * everything from the start byte. A message too long for one frame goes
 * as a first frame, middle ones and a last, each with a sequence number
 * after the control byte, the service and command in the first only.
 * Payloads are TLVs with a length of 7-bit groups, high group first.
 * The sensor service wraps its requests in one TLV 0x81, the device
 * service does not. Numbers in requests and results are big endian;
 * sensor samples are little endian. A result is TLV 0x7f holding
 * XPRO_RESULT_OK on success. */
#ifndef XPRO_PROTO_H
#define XPRO_PROTO_H
#include <stdbool.h>
#include <stdint.h>

#define XPRO_FRAME       128
#define XPRO_TO_HUB      0x21
#define XPRO_TO_AP       0x12
#define XPRO_SOF         0x5a
#define XPRO_HEADER      4
#define XPRO_BODY_MAX    (XPRO_FRAME - XPRO_HEADER - 2)
#define XPRO_PAYLOAD_MAX (XPRO_BODY_MAX - 3)
#define XPRO_MESSAGE_MAX 1062
#define XPRO_FRAMES_MAX  9

#define XPRO_SINGLE 0
#define XPRO_FIRST  1
#define XPRO_MIDDLE 2
#define XPRO_LAST   3

#define XPRO_SVC_DEVICE 0x01
#define XPRO_SVC_SENSOR 0x15

#define XPRO_DEV_SET_TIME 0x05
#define XPRO_DEV_VERSION  0x07

#define XPRO_SNS_ACTIVATE   0x01
#define XPRO_SNS_DEACTIVATE 0x02
#define XPRO_SNS_BATCH      0x04
#define XPRO_SNS_FLUSH      0x05
#define XPRO_SNS_PARAMETER  0x06
#define XPRO_SNS_SET_ULPM   0x0a
#define XPRO_SNS_REPORT     0x81

#define XPRO_ACCEL        0x00
#define XPRO_GYRO         0x01
#define XPRO_MAG          0x02
#define XPRO_LIGHT        0x05
#define XPRO_PRESSURE     0x06
#define XPRO_IR           0x07
#define XPRO_CAPACITANCE  0x09
#define XPRO_GPS          0x0a
#define XPRO_HEART_RATE   0x40
#define XPRO_STEP_COUNTER 0x42
#define XPRO_WRIST_TILT   0x44
#define XPRO_WEAR         0x62
#define XPRO_FLP          0x63

#define XPRO_TAG_CONTAINER 0x81
#define XPRO_TAG_VERSION   0x07
#define XPRO_TAG_RESULT    0x7f
#define XPRO_RESULT_OK     100000

enum {
	XPRO_OK,
	XPRO_MORE,
	XPRO_BAD
};

uint16_t xpro_crc16(const uint8_t *data, unsigned len);

/* A one-frame message to the hub; 0 if the payload does not fit. */
unsigned xpro_encode(uint8_t frame[XPRO_FRAME], uint8_t svc, uint8_t cmd, const uint8_t *payload,
		     unsigned len);

struct xpro_frame {
	uint8_t ctrl, fsn, svc, cmd;
	const uint8_t *data;
	unsigned len;
};

/* A frame from the hub: XPRO_OK, or XPRO_BAD with the reason in *why. */
int xpro_decode(const uint8_t frame[XPRO_FRAME], struct xpro_frame *decoded, const char **why);

/* The frames of one message from the hub, put back together. */
struct xpro_rx {
	bool started;
	uint8_t svc, cmd, fsn;
	unsigned len;
	uint8_t data[XPRO_MESSAGE_MAX];
};

/* XPRO_OK when receiver holds a whole message, XPRO_MORE while one is coming,
 * XPRO_BAD for a frame that does not belong. */
int xpro_rx_feed(struct xpro_rx *receiver, const uint8_t frame[XPRO_FRAME], const char **why);

unsigned xpro_put_len(uint8_t *out, unsigned len);
/* The bytes the length took, or -EINVAL. */
int xpro_get_len(const uint8_t *data, unsigned avail, unsigned *len);

struct xpro_tlv {
	uint8_t tag;
	unsigned len;
	const uint8_t *value;
};

/* The next TLV at *pos before end, which it then passes; false at the end
 * or on a TLV that runs over it. */
bool xpro_tlv_next(const uint8_t **pos, const uint8_t *end, struct xpro_tlv *tlv);

unsigned xpro_version_request(uint8_t *out);
unsigned xpro_time_request(uint8_t *out, uint32_t secs, uint16_t zone);
unsigned xpro_sensor_request(uint8_t *out, uint8_t sensor);
unsigned xpro_activate_request(uint8_t *out, uint8_t sensor, uint8_t option);
unsigned xpro_batch_request(uint8_t *out, uint8_t sensor, uint32_t period_ms, uint32_t timeout_ms);
unsigned xpro_parameter_request(uint8_t *out, uint8_t sensor, const uint8_t *value, uint8_t len);
/* Watch mode: the hub takes the panel and shows the time with the AP
 * off, in a theme of the given style, colour depth and size, and powers
 * itself off below off_mv. */
unsigned xpro_ulpm_request(uint8_t *out, uint8_t style, uint8_t depth, uint16_t width,
			   uint16_t height, uint16_t off_mv, uint16_t low_mv);

/* The result code of a reply, in it or in its container; -1 if none. */
int64_t xpro_result(const uint8_t *data, unsigned len);
/* The version string of a version reply, cut to max - 1; false if none. */
bool xpro_version(const uint8_t *data, unsigned len, char *out, unsigned max);

struct xpro_report {
	uint8_t sensor, status;
	const uint8_t *data;
	unsigned len;
};

bool xpro_report(const uint8_t *data, unsigned len, struct xpro_report *report);
/* A wear report: 1 on the wrist, 0 off it, -1 with no sample. */
int xpro_wear(const struct xpro_report *report);

/* A position, or the satellites in view. */
#define XPRO_FLP_RECORD 32

enum {
	XPRO_FLP_FIX,
	XPRO_FLP_SATELLITES
};

/* Degrees, m/s, m and seconds; passed unless the hub found it too inaccurate. */
struct xpro_fix {
	bool passed;
	float lat, lon, speed, accuracy, altitude, heading;
	uint32_t time;
};

/* -EINVAL for an unknown record. */
int xpro_flp(const uint8_t rec[XPRO_FLP_RECORD], struct xpro_fix *fix);
unsigned xpro_flp_satellites(const uint8_t rec[XPRO_FLP_RECORD], unsigned *system);
/* In 1/4096 hPa; false outside the LPS22HB's 260-1260 hPa. */
bool xpro_pressure(const struct xpro_report *report, int32_t *pressure);
#endif
