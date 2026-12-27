/* Objects are 6 bytes in the table: type, address low and high, size - 1,
 * instances - 1, report ids per instance. Report ids count up from 1
 * through the objects in address order, which is not always table order.
 * A T9 message is report id, status, x and y high bytes, their low
 * nibbles, area and amplitude; a finger is down while detected, unless
 * released or suppressed. A T100 message is report id, status (detect,
 * type and event), then x and y as 16 bits, low byte first. */
#include <string.h>
#include "mxt.h"

#define T9_DETECT     0x80
#define T9_PRESS      0x40
#define T9_RELEASE    0x20
#define T9_SUPPRESS   0x02
#define T9_WIDE_MIN   0x04
#define T100_DETECT   0x80
#define T100_TYPE     0x70
#define T100_PALM     0x60
#define T100_EVENT    0x0f
#define T100_SUPPRESS 3
#define T100_RELEASE  5

static unsigned address(const uint8_t *o)
{
	return (unsigned)(o[1] | o[2] << 8);
}

bool mxt_parse(uint8_t *table, unsigned n, struct mxt_map *m)
{
	memset(m, 0, sizeof *m);
	if (n > MXT_MAX_OBJECTS)
		return false;
	for (unsigned i = 1; i < n; i++)
		for (unsigned j = i; j && address(table + (j - 1) * MXT_OBJECT_SIZE) >
						  address(table + j * MXT_OBJECT_SIZE);
		     j--) {
			uint8_t t[MXT_OBJECT_SIZE], *a = table + (j - 1) * MXT_OBJECT_SIZE,
						    *b = table + j * MXT_OBJECT_SIZE;
			memcpy(t, a, sizeof t);
			memcpy(a, b, sizeof t);
			memcpy(b, t, sizeof t);
		}
	unsigned id = 1;
	for (unsigned i = 0; i < n; i++) {
		const uint8_t *o = table + i * MXT_OBJECT_SIZE;
		unsigned ids = (unsigned)o[5] * (o[4] + 1u);
		if (o[0] == MXT_T5_MESSAGE) {
			m->msg_addr = (uint16_t)address(o);
			m->msg_size = o[3];
		} else if (o[0] == MXT_T9_TOUCH && ids) {
			m->t9_addr = (uint16_t)address(o);
			m->t9_size = (uint8_t)(o[3] + 1);
			m->t9_first_id = (uint8_t)id;
			m->t9_ids = (uint8_t)ids;
		} else if (o[0] == MXT_T100_TOUCH && ids > 2) {
			m->t100_addr = (uint16_t)address(o);
			m->t100_size = (uint8_t)(o[3] + 1);
			m->t100_first_id = (uint8_t)(id + 2);
			m->t100_ids = (uint8_t)(ids - 2);
		} else if (o[0] == MXT_T42_SUPPRESS) {
			m->t42_addr = (uint16_t)address(o);
			m->t42_id = ids ? (uint8_t)id : 0;
		} else if (o[0] == MXT_T7_POWER) {
			m->t7_addr = (uint16_t)address(o);
		} else if (o[0] == MXT_T46_CTE) {
			m->t46_addr = (uint16_t)address(o);
		} else if (o[0] == MXT_T62_NOISE) {
			m->t62_addr = (uint16_t)address(o);
		} else if (o[0] == MXT_T6_COMMAND) {
			m->t6_addr = (uint16_t)address(o);
			m->t6_id = ids ? (uint8_t)id : 0;
		} else if (o[0] == MXT_T8_ACQUIRE) {
			m->t8_addr = (uint16_t)address(o);
		} else if (o[0] == MXT_T72_NOISE) {
			m->t72_addr = (uint16_t)address(o);
		} else if (o[0] == MXT_T104_AUXTOUCH) {
			m->t104_addr = (uint16_t)address(o);
		} else if (o[0] == MXT_T111_SELFCAP) {
			m->t111_addr = (uint16_t)address(o);
		}
		id += ids;
		if (id > 255)
			return false;
	}
	return m->msg_size >= 7 && (m->t9_ids || m->t100_ids);
}

/* From the vendor's atmxt-r3_large.tdat, its enter and exit records. */
/* clang-format off */
static const struct { uint8_t object, offset, asleep, awake; } power_writes[MXT_POWER_WRITES] = {
	{ MXT_T7_POWER, 0, 100, 16 },
	{ MXT_T7_POWER, 1, 100, 10 },
	{ MXT_T7_POWER, 2, 0, 10 },
	{ MXT_T7_POWER, 3, 0, 2 },
	{ MXT_T9_TOUCH, 7, 75, 85 },
	{ MXT_T46_CTE, 2, 8, 32 },
	{ MXT_T46_CTE, 3, 8, 32 },
	{ MXT_T62_NOISE, 24, 8, 100 },
	{ MXT_T42_SUPPRESS, 0, 65, 67 },
	{ MXT_T42_SUPPRESS, 2, 20, 50 },
	{ MXT_T42_SUPPRESS, 3, 20, 45 },
	{ MXT_T42_SUPPRESS, 4, 64, 0 },
};
/* clang-format on */

bool mxt_power_write(const struct mxt_map *m, unsigned i, bool asleep, uint16_t *addr, uint8_t *val)
{
	uint16_t base = 0;
	switch (power_writes[i].object) {
	case MXT_T7_POWER:
		base = m->t7_addr;
		break;
	case MXT_T9_TOUCH:
		base = m->t9_addr;
		break;
	case MXT_T42_SUPPRESS:
		base = m->t42_addr;
		break;
	case MXT_T46_CTE:
		base = m->t46_addr;
		break;
	case MXT_T62_NOISE:
		base = m->t62_addr;
		break;
	}
	if (!base || (m->t100_ids && power_writes[i].object != MXT_T7_POWER))
		return false;
	*addr = (uint16_t)(base + power_writes[i].offset);
	*val = asleep ? power_writes[i].asleep : power_writes[i].awake;
	return true;
}

/* Events 5 (idle, unplugged) and 6 (active, unplugged) of the patch in
 * the vendor's atmel_touch.fw (at 0x24832 and 0x2486a). Offsets past an
 * object's first instance reach into the next one, as the vendor's do. */
/* clang-format off */
static const struct { uint8_t object, offset, idle, awake; } idle_writes[MXT_IDLE_WRITES] = {
	{ MXT_T7_POWER, 0, 64, 16 },
	{ MXT_T7_POWER, 2, 3, 30 },
	{ MXT_T8_ACQUIRE, 2, 5, 3 },
	{ MXT_T111_SELFCAP, 6, 20, 10 },
	{ MXT_T111_SELFCAP, 38, 20, 10 },
	{ MXT_T8_ACQUIRE, 11, 8, 1 },
	{ MXT_T42_SUPPRESS, 11, 0, 4 },
	{ MXT_T72_NOISE, 0, 1, 11 },
	{ MXT_T100_TOUCH, 30, 32, 32 },
	{ MXT_T104_AUXTOUCH, 2, 32, 32 },
	{ MXT_T104_AUXTOUCH, 7, 32, 32 },
};
/* clang-format on */

bool mxt_idle_write(const struct mxt_map *m, unsigned i, bool idle, uint16_t *addr, uint8_t *val)
{
	uint16_t base = 0;
	switch (idle_writes[i].object) {
	case MXT_T7_POWER:
		base = m->t7_addr;
		break;
	case MXT_T8_ACQUIRE:
		base = m->t8_addr;
		break;
	case MXT_T42_SUPPRESS:
		base = m->t42_addr;
		break;
	case MXT_T72_NOISE:
		base = m->t72_addr;
		break;
	case MXT_T100_TOUCH:
		base = m->t100_addr;
		break;
	case MXT_T104_AUXTOUCH:
		base = m->t104_addr;
		break;
	case MXT_T111_SELFCAP:
		base = m->t111_addr;
		break;
	}
	if (!base)
		return false;
	*addr = (uint16_t)(base + idle_writes[i].offset);
	*val = idle ? idle_writes[i].idle : idle_writes[i].awake;
	return true;
}

static bool t100_finger(const struct mxt_map *m, uint8_t id)
{
	return m->t100_ids && id >= m->t100_first_id && id < m->t100_first_id + m->t100_ids;
}

bool mxt_is_palm(const struct mxt_map *map, const uint8_t *msg)
{
	if (t100_finger(map, msg[0]))
		return (msg[1] & (T100_DETECT | T100_TYPE)) == (T100_DETECT | T100_PALM);
	return map->t42_id && msg[0] == map->t42_id && msg[1] & 1;
}

bool mxt_is_reset(const struct mxt_map *map, const uint8_t *msg)
{
	return map->t6_id && msg[0] == map->t6_id && msg[1] & MXT_T6_RESET;
}

bool mxt_is_wide(uint8_t range_hi)
{
	return range_hi >= T9_WIDE_MIN;
}

bool mxt_decode(const struct mxt_map *map, const uint8_t *msg, struct mxt_touch *touch)
{
	if (t100_finger(map, msg[0])) {
		unsigned event = msg[1] & T100_EVENT;
		touch->finger = (uint8_t)(msg[0] - map->t100_first_id);
		touch->down = (msg[1] & T100_DETECT) && event != T100_RELEASE &&
			      event != T100_SUPPRESS;
		touch->tap = false;
		touch->x = (uint16_t)(msg[2] | msg[3] << 8);
		touch->y = (uint16_t)(msg[4] | msg[5] << 8);
		return true;
	}
	if (!map->t9_ids || msg[0] < map->t9_first_id || msg[0] >= map->t9_first_id + map->t9_ids)
		return false;
	touch->finger = (uint8_t)(msg[0] - map->t9_first_id);
	touch->down = (msg[1] & T9_DETECT) && !(msg[1] & (T9_RELEASE | T9_SUPPRESS));
	/* A tap shorter than a scan comes as one press and release. */
	touch->tap = (msg[1] & (T9_PRESS | T9_RELEASE | T9_SUPPRESS)) == (T9_PRESS | T9_RELEASE);
	touch->x = (uint16_t)(msg[2] << 4 | msg[4] >> 4);
	touch->y = (uint16_t)(msg[3] << 4 | (msg[4] & 0x0f));
	if (!map->wide_x)
		touch->x >>= 2;
	if (!map->wide_y)
		touch->y >>= 2;
	return true;
}
