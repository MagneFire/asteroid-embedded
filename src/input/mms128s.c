#include <string.h>
#include "mms128s.h"

#define DOWN         0x80
#define PALM         0x10
#define ID           0x0f
#define NOTIFY_EVENT 0x0e
#define ERROR_EVENT  0x0f
#define NOT_READY    0x12
#define CMD_CONTROL  0x22
#define CONTROL_LOAD 0x80

void mms128s_load_cmd(bool start, uint8_t out[MMS128S_CMD_LEN])
{
	out[0] = MMS128S_REG_CMD;
	out[1] = CMD_CONTROL;
	out[2] = CONTROL_LOAD;
	out[3] = start ? 0 : 1;
}

void mms128s_item_select(const struct mms128s_item *it, uint8_t out[MMS128S_CMD_LEN])
{
	out[0] = MMS128S_REG_SELECT;
	out[1] = it->category;
	out[2] = it->offset;
	out[3] = it->size;
}

unsigned mms128s_encode_item(const struct mms128s_item *item, uint8_t out[MMS128S_ITEM_MAX + 1])
{
	bool row = item->size != 1 && item->size != 2 && item->size != 4;
	out[0] = MMS128S_REG_SET;
	for (unsigned i = 0; i < item->size; i++)
		out[1 + i] = row ? mms128s_rows[item->value + i] :
				   (uint8_t)((uint32_t)item->value >> (8 * i));
	return 1u + item->size;
}

enum mms128s_size mms128s_size(uint8_t size)
{
	if (!size)
		return MMS128S_SIZE_NONE;
	if (size == NOT_READY)
		return MMS128S_SIZE_NOT_READY;
	if (size > MMS128S_PACKET_MAX || size % MMS128S_EVENT_LEN)
		return MMS128S_SIZE_BAD;
	return MMS128S_SIZE_OK;
}

void mms128s_parse(const uint8_t *buf, unsigned n, struct mms128s_packet *p)
{
	memset(p, 0, sizeof *p);
	if (n && buf[0] == NOTIFY_EVENT) {
		p->kind = MMS128S_NOISE;
		return;
	}
	if (n && buf[0] == ERROR_EVENT) {
		p->kind = MMS128S_FAULT;
		return;
	}
	for (unsigned i = 0; i + MMS128S_EVENT_LEN <= n && p->count < MMS128S_MAX_EVENTS;
	     i += MMS128S_EVENT_LEN) {
		const uint8_t *b = buf + i;
		unsigned id = b[0] & ID;
		if (!id || id > MMS128S_MAX_EVENTS) {
			p->kind = MMS128S_BAD_ID;
			p->count = 0;
			return;
		}
		p->events[p->count++] = (struct mms128s_event){
			.id = (uint8_t)(id - 1),
			.down = b[0] & DOWN,
			.palm = b[0] & PALM,
			.x = (uint16_t)((b[1] & 0x0f) << 8 | b[2]),
			.y = (uint16_t)((b[1] >> 4) << 8 | b[3]),
		};
	}
}

static int on_screen(unsigned v)
{
	return v > MMS128S_MAX_XY ? MMS128S_MAX_XY : (int)v;
}

void mms128s_follow_reset(struct mms128s_follow *f)
{
	memset(f, 0, sizeof *f);
	f->id = -1;
}

void mms128s_follow_drop(struct mms128s_follow *f)
{
	f->id = -1;
	f->blocked = f->down != 0;
}

static void put(struct touch *out, unsigned *n, enum touch_event ev, int x, int y)
{
	if (*n < MMS128S_OUT_MAX)
		out[(*n)++] = (struct touch){ ev, x, y, ev == TOUCH_DOWN || ev == TOUCH_MOVE, 0 };
}

unsigned mms128s_follow(struct mms128s_follow *f, const struct mms128s_packet *p, struct touch *out)
{
	unsigned n = 0;
	for (unsigned i = 0; i < p->count; i++) {
		const struct mms128s_event *e = &p->events[i];
		if (e->down)
			f->down |= (uint16_t)(1u << e->id);
		else
			f->down &= (uint16_t)~(1u << e->id);
		if (e->down && e->palm && !f->palm) {
			if (f->id >= 0)
				put(out, &n, TOUCH_UP, f->x, f->y);
			put(out, &n, TOUCH_PALM, f->x, f->y);
			f->palm = true;
			f->id = -1;
			continue;
		}
		if (f->palm || f->blocked) {
			if (!f->down)
				f->palm = f->blocked = false;
			continue;
		}
		if (f->id < 0 && !e->down)
			continue;
		if (f->id >= 0 && e->id != f->id)
			continue;
		if (!e->down) {
			put(out, &n, TOUCH_UP, f->x, f->y);
			f->id = -1;
			f->blocked = f->down != 0;
			continue;
		}
		f->x = on_screen(e->x);
		f->y = on_screen(e->y);
		put(out, &n, f->id < 0 ? TOUCH_DOWN : TOUCH_MOVE, f->x, f->y);
		f->id = e->id;
	}
	return n;
}
