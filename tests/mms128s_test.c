#include <stdio.h>
#include <string.h>
#include "input/mms128s.h"
#include "check.h"

static void event(uint8_t *b, unsigned id, bool down, bool palm, unsigned x, unsigned y)
{
	b[0] = (uint8_t)((down ? 0x80 : 0) | (palm ? 0x10 : 0) | 0x20 | (id + 1));
	b[1] = (uint8_t)((y >> 8) << 4 | (x >> 8));
	b[2] = (uint8_t)x;
	b[3] = (uint8_t)y;
	memset(b + 4, 9, 4);
}

static unsigned feed(struct mms128s_follow *f, const uint8_t *buf, unsigned n, struct touch *out)
{
	struct mms128s_packet p;
	mms128s_parse(buf, n, &p);
	return mms128s_follow(f, &p, out);
}

static bool is(const struct touch *t, enum touch_event ev, int x, int y)
{
	return t->event == ev && t->x == x && t->y == y &&
	       t->down == (ev == TOUCH_DOWN || ev == TOUCH_MOVE);
}

static bool sends(const uint8_t *b, const char *want, unsigned n)
{
	return !memcmp(b, want, n);
}

static void settings(void)
{
	uint8_t cmd[MMS128S_CMD_LEN], set[MMS128S_ITEM_MAX + 1];
	mms128s_load_cmd(true, cmd);
	CHECK(sends(cmd, "\xa0\x22\x80\x00", 4));
	mms128s_load_cmd(false, cmd);
	CHECK(sends(cmd, "\xa0\x22\x80\x01", 4));

	static const struct mms128s_item byte = { 7, 0x1f, 1, 0xf6 }, half = { 1, 0x22, 2, 0x320 },
					 word = { 1, 0x2c, 4, 0x2420 };
	mms128s_item_select(&half, cmd);
	CHECK(sends(cmd, "\xa1\x01\x22\x02", 4));
	CHECK(mms128s_encode_item(&byte, set) == 2 && sends(set, "\xa3\xf6", 2));
	CHECK(mms128s_encode_item(&half, set) == 3 && sends(set, "\xa3\x20\x03", 3));
	CHECK(mms128s_encode_item(&word, set) == 5 && sends(set, "\xa3\x20\x24\x00\x00", 5));

	unsigned row = 0, channels = 0;
	for (unsigned i = 0; i < mms128s_config_n; i++) {
		const struct mms128s_item *it = &mms128s_config[i];
		CHECK(it->size && it->size <= MMS128S_ITEM_MAX);
		if (it->size != 1 && it->size != 2 && it->size != 4) {
			CHECK(it->value == row);
			row += it->size;
		}
		if (i && it[-1].category == it->category)
			CHECK(it->offset >= it[-1].offset + it[-1].size);
		if (!it->category && (it->offset == 0x0b || it->offset == 0x0c))
			channels += it->value == 7;
	}
	CHECK(mms128s_config_n == 207 && channels == 2);
	const struct mms128s_item *last = NULL;
	for (unsigned i = 0; i < mms128s_config_n; i++)
		if (mms128s_config[i].category == 8)
			last = &mms128s_config[i];
	CHECK(last && mms128s_encode_item(last, set) == 8 &&
	      sends(set, "\xa3\x41\x38\x37\x35\x33\x31\x34", 8));
}

static void sizes(void)
{
	CHECK(mms128s_size(0) == MMS128S_SIZE_NONE);
	CHECK(mms128s_size(0x12) == MMS128S_SIZE_NOT_READY);
	CHECK(mms128s_size(8) == MMS128S_SIZE_OK);
	CHECK(mms128s_size(80) == MMS128S_SIZE_OK);
	CHECK(mms128s_size(88) == MMS128S_SIZE_BAD);
	CHECK(mms128s_size(9) == MMS128S_SIZE_BAD);
	CHECK(mms128s_size(0xff) == MMS128S_SIZE_BAD);
}

static void parse(void)
{
	uint8_t buf[MMS128S_PACKET_MAX];
	struct mms128s_packet p;

	event(buf, 0, true, false, 0x123, 0x0ab);
	event(buf + 8, 9, false, false, 5, 0x13f);
	mms128s_parse(buf, 16, &p);
	CHECK(p.kind == MMS128S_FINGERS && p.count == 2);
	CHECK(p.events[0].id == 0 && p.events[0].down && !p.events[0].palm &&
	      p.events[0].x == 0x123 && p.events[0].y == 0x0ab);
	CHECK(p.events[1].id == 9 && !p.events[1].down && p.events[1].x == 5 &&
	      p.events[1].y == 0x13f);

	event(buf, 2, true, true, 100, 100);
	mms128s_parse(buf, 8, &p);
	CHECK(p.count == 1 && p.events[0].palm && p.events[0].down);

	buf[0] = 0x0e;
	buf[1] = 3;
	mms128s_parse(buf, 8, &p);
	CHECK(p.kind == MMS128S_NOISE && p.count == 0);
	buf[0] = 0x0f;
	mms128s_parse(buf, 8, &p);
	CHECK(p.kind == MMS128S_FAULT && p.count == 0);

	event(buf, 0, true, false, 1, 1);
	event(buf + 8, 0, true, false, 1, 1);
	buf[8] = 0x80;
	mms128s_parse(buf, 16, &p);
	CHECK(p.kind == MMS128S_BAD_ID && p.count == 0);
	buf[8] = 0x8b;
	mms128s_parse(buf, 16, &p);
	CHECK(p.kind == MMS128S_BAD_ID && p.count == 0);
}

static void follow(void)
{
	struct mms128s_follow f;
	struct touch out[MMS128S_OUT_MAX];
	uint8_t buf[MMS128S_PACKET_MAX];
	mms128s_follow_reset(&f);

	event(buf, 0, true, false, 10, 300);
	CHECK(feed(&f, buf, 8, out) == 1 && is(&out[0], TOUCH_DOWN, 10, 300));
	event(buf, 0, true, false, 20, 290);
	event(buf + 8, 1, true, false, 200, 200);
	CHECK(feed(&f, buf, 16, out) == 1 && is(&out[0], TOUCH_MOVE, 20, 290));
	event(buf, 1, true, false, 210, 200);
	CHECK(feed(&f, buf, 8, out) == 0);
	event(buf, 0, false, false, 25, 280);
	CHECK(feed(&f, buf, 8, out) == 1 && is(&out[0], TOUCH_UP, 20, 290));

	event(buf, 1, true, false, 220, 200);
	CHECK(feed(&f, buf, 8, out) == 0);
	event(buf, 1, false, false, 220, 200);
	CHECK(feed(&f, buf, 8, out) == 0);
	event(buf, 3, true, false, 50, 60);
	CHECK(feed(&f, buf, 8, out) == 1 && is(&out[0], TOUCH_DOWN, 50, 60));

	event(buf, 4, true, true, 160, 160);
	CHECK(feed(&f, buf, 8, out) == 2 && is(&out[0], TOUCH_UP, 50, 60) &&
	      out[1].event == TOUCH_PALM);
	event(buf, 3, true, false, 55, 60);
	event(buf + 8, 4, true, true, 160, 160);
	CHECK(feed(&f, buf, 16, out) == 0);
	event(buf, 3, false, false, 55, 60);
	event(buf + 8, 4, false, false, 160, 160);
	CHECK(feed(&f, buf, 16, out) == 0);
	event(buf, 0, true, false, 1, 2);
	CHECK(feed(&f, buf, 8, out) == 1 && is(&out[0], TOUCH_DOWN, 1, 2));

	event(buf, 0, true, false, 320, 4095);
	CHECK(feed(&f, buf, 8, out) == 1 && is(&out[0], TOUCH_MOVE, 319, 319));

	mms128s_follow_drop(&f);
	event(buf, 0, true, false, 5, 5);
	CHECK(feed(&f, buf, 8, out) == 0);
	event(buf, 0, false, false, 5, 5);
	CHECK(feed(&f, buf, 8, out) == 0);
	event(buf, 0, true, false, 6, 6);
	CHECK(feed(&f, buf, 8, out) == 1 && is(&out[0], TOUCH_DOWN, 6, 6));

	mms128s_follow_reset(&f);
	event(buf, 2, true, false, 100, 120);
	event(buf + 8, 2, false, false, 100, 120);
	CHECK(feed(&f, buf, 16, out) == 2 && is(&out[0], TOUCH_DOWN, 100, 120) &&
	      is(&out[1], TOUCH_UP, 100, 120));
	CHECK(f.id < 0 && !f.down && !f.blocked);

	mms128s_follow_reset(&f);
	for (unsigned i = 0; i < MMS128S_MAX_EVENTS; i++)
		event(buf + 8 * i, 0, !(i & 1), false, 10 * i, 10);
	CHECK(feed(&f, buf, MMS128S_PACKET_MAX, out) == MMS128S_OUT_MAX);
	CHECK(f.id < 0 && !f.down);
}

int main(void)
{
	settings();
	sizes();
	parse();
	follow();
	if (failures)
		printf("%d failures\n", failures);
	else
		printf("mms128s: all passed\n");
	return failures != 0;
}
