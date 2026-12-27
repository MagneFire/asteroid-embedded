/* Atmel maXTouch: what the object table says and what a touch message
 * means, no hardware involved. */
#ifndef MXT_H
#define MXT_H
#include <stdbool.h>
#include <stdint.h>

#define MXT_OBJECT_SIZE   6
#define MXT_MAX_OBJECTS   40
#define MXT_T5_MESSAGE    5
#define MXT_T6_COMMAND    6
#define MXT_T9_TOUCH      9
#define MXT_T7_POWER      7
#define MXT_T8_ACQUIRE    8
#define MXT_T42_SUPPRESS  42
#define MXT_T46_CTE       46
#define MXT_T62_NOISE     62
#define MXT_T72_NOISE     72
#define MXT_T100_TOUCH    100
#define MXT_T104_AUXTOUCH 104
#define MXT_T111_SELFCAP  111
/* T6: writing 1 here calibrates; its messages' status byte. */
#define MXT_T6_CALIBRATE 2
#define MXT_T6_RESET     0x80
#define MXT_T6_CAL       0x10
/* T100: its configuration byte, whose bit 5 swaps x and y, and the
 * x and y ranges. */
#define MXT_T100_CFG1     1
#define MXT_T100_SWITCHXY 0x20
#define MXT_T100_XRANGE   13
#define MXT_T100_YRANGE   24

struct mxt_map {
	uint16_t msg_addr; /* T5, where messages are read */
	uint8_t msg_size;  /* its length without the checksum */
	uint16_t t9_addr;
	uint8_t t9_size;
	uint8_t t9_first_id; /* report id of the first finger */
	uint8_t t9_ids;
	/* Set after mxt_parse, from the T9's range: 12 bits instead of 10. */
	bool wide_x, wide_y;
	/* A T100 instead of a T9: its first two report ids are the
	 * screen's, the fingers' follow. */
	uint16_t t100_addr;
	uint8_t t100_size, t100_first_id, t100_ids;
	uint8_t t42_id; /* 0 without touch suppression */
	uint16_t t7_addr, t42_addr, t46_addr, t62_addr;
	uint16_t t6_addr, t8_addr, t72_addr, t104_addr, t111_addr;
	uint8_t t6_id;
};

struct mxt_touch {
	uint8_t finger;
	bool down, tap;
	uint16_t x, y;
};

/* Fills in the map from count object table entries, false without T5 or a
 * T9 or T100;
 * the entries get sorted by address. */
bool mxt_parse(uint8_t *table, unsigned count, struct mxt_map *map);
/* Whether the x (or y) range bytes of T9 ask for 12 bits. */
bool mxt_is_wide(uint8_t range_hi);
/* Decodes a message, false if it is not a touch. x and y are in the
 * chip's range: for T9 12 or 10 bits as the map says, for T100
 * 16 bits. */
bool mxt_decode(const struct mxt_map *map, const uint8_t *msg, struct mxt_touch *touch);
/* Whether a message says touch suppression, a palm, has just started,
 * or a T100 finger turned out to be one. */
bool mxt_is_palm(const struct mxt_map *map, const uint8_t *msg);
/* Whether a message is T6 saying the chip has reset. */
bool mxt_is_reset(const struct mxt_map *map, const uint8_t *msg);
/* The vendor's settings for asleep and awake: entry i of
 * MXT_POWER_WRITES, as the register and its value; false if that object
 * is not on this chip. They are smelt's, so a T100 chip only gets the
 * power object's. */
#define MXT_POWER_WRITES 12
bool mxt_power_write(const struct mxt_map *map, unsigned i, bool asleep, uint16_t *addr,
		     uint8_t *val);
/* LG's idle settings for narwhal's T100 chip and their awake values:
 * entry i of MXT_IDLE_WRITES, false if that object is not on this chip.
 * Calibration (T6) comes before them going idle and after them waking. */
#define MXT_IDLE_WRITES 11
bool mxt_idle_write(const struct mxt_map *map, unsigned i, bool idle, uint16_t *addr, uint8_t *val);
#endif
