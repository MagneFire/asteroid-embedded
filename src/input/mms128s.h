/* Melfas MMS128S settings and packets, no hardware involved. */
#ifndef MMS128S_H
#define MMS128S_H
#include <stdbool.h>
#include <stdint.h>
#include "input/touch.h"

#define MMS128S_REG_NOISE     0x30
#define MMS128S_REG_TA        0x32
#define MMS128S_REG_SIZE      0x0f
#define MMS128S_REG_EVENTS    0x10
#define MMS128S_REG_ERASE_DEF 0xb0
#define MMS128S_REG_CMD       0xa0
#define MMS128S_REG_SELECT    0xa1
#define MMS128S_REG_GET       0xa2
#define MMS128S_REG_SET       0xa3
#define MMS128S_REG_FW        0xe1
#define MMS128S_REG_REVISION  0xf0

#define MMS128S_NOISE_ON  0x01
#define MMS128S_NOISE_OFF 0x02
#define MMS128S_TA_ON     0x02
#define MMS128S_TA_OFF    0x03

#define MMS128S_EVENT_LEN  8
#define MMS128S_MAX_EVENTS 10
#define MMS128S_PACKET_MAX (MMS128S_EVENT_LEN * MMS128S_MAX_EVENTS)
#define MMS128S_MAX_XY     319
#define MMS128S_OUT_MAX    3

struct mms128s_item {
	uint8_t category, offset, size;
	/* With a size other than 1, 2 or 4, an index into mms128s_rows. */
	uint16_t value;
};

#define MMS128S_ITEM_MAX 21
#define MMS128S_CMD_LEN  4

extern const struct mms128s_item mms128s_config[];
extern const unsigned mms128s_config_n;
extern const uint8_t mms128s_rows[];

enum mms128s_size {
	MMS128S_SIZE_OK,
	MMS128S_SIZE_NONE,
	MMS128S_SIZE_NOT_READY,
	MMS128S_SIZE_BAD
};

enum mms128s_kind {
	MMS128S_FINGERS,
	MMS128S_NOISE,
	MMS128S_FAULT,
	MMS128S_BAD_ID
};

struct mms128s_event {
	uint8_t id;
	bool down, palm;
	uint16_t x, y;
};

struct mms128s_packet {
	enum mms128s_kind kind;
	unsigned count;
	struct mms128s_event events[MMS128S_MAX_EVENTS];
};

struct mms128s_follow {
	uint16_t down;
	int id;
	bool palm, blocked;
	int x, y;
};

void mms128s_load_cmd(bool start, uint8_t out[MMS128S_CMD_LEN]);
void mms128s_item_select(const struct mms128s_item *item, uint8_t out[MMS128S_CMD_LEN]);
unsigned mms128s_encode_item(const struct mms128s_item *item, uint8_t out[MMS128S_ITEM_MAX + 1]);

enum mms128s_size mms128s_size(uint8_t size);
void mms128s_parse(const uint8_t *buf, unsigned len, struct mms128s_packet *packet);
void mms128s_follow_reset(struct mms128s_follow *follow);
void mms128s_follow_drop(struct mms128s_follow *follow);
unsigned mms128s_follow(struct mms128s_follow *follow, const struct mms128s_packet *packet,
			struct touch *out);
#endif
