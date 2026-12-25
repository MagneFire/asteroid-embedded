#include <stdio.h>
#include <string.h>
#include "input/raydium.h"

static int failures;
#define CHECK(x)                                                       \
	do {                                                           \
		if (!(x)) {                                            \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #x); \
			failures++;                                    \
		}                                                      \
	} while (0)

static void point(uint8_t *buf, unsigned i, uint8_t id, unsigned x, unsigned y, unsigned wx,
		  unsigned wy)
{
	uint8_t *p = buf + i * RAYDIUM_POINT_LEN;
	p[0] = id;
	p[1] = (uint8_t)x;
	p[2] = (uint8_t)(x >> 8);
	p[3] = (uint8_t)y;
	p[4] = (uint8_t)(y >> 8);
	p[5] = 0x34;
	p[6] = 0x12;
	p[7] = (uint8_t)wx;
	p[8] = (uint8_t)(wx >> 8);
	p[9] = (uint8_t)wy;
	p[10] = (uint8_t)(wy >> 8);
}

int main(void)
{
	struct raydium_report r;
	uint8_t st[RAYDIUM_STATUS_LEN], pts[RAYDIUM_POINTS_LEN];

	memset(pts, 0xee, sizeof pts);
	st[0] = 0;
	st[1] = 1;
	raydium_parse(st, pts, 0, &r);
	CHECK(!r.fresh && !r.bad && !r.palm && r.count == 0 && !raydium_follow(&r, -1));
	CHECK(raydium_points_len(st) == RAYDIUM_POINT_LEN);

	st[0] = 7;
	st[1] = 1;
	point(pts, 0, 3, 0x123, 0x185, 9, 11);
	raydium_parse(st, pts, 0, &r);
	CHECK(r.fresh && !r.bad && r.count == 1);
	CHECK(r.points[0].id == 3 && r.points[0].x == 0x123 && r.points[0].y == 0x185);
	CHECK(r.points[0].pressure == 0x1234 && r.points[0].wx == 9 && r.points[0].wy == 11);
	CHECK(raydium_follow(&r, -1) == &r.points[0] && raydium_follow(&r, 3) == &r.points[0] &&
	      !raydium_follow(&r, 0));

	st[1] = 2;
	point(pts, 1, 5, 10, 380, 1, 1);
	raydium_parse(st, pts, 0, &r);
	CHECK(r.count == 2 && r.points[1].id == 5 && r.points[1].x == 10 && r.points[1].y == 380);
	CHECK(raydium_follow(&r, 5) == &r.points[1] && raydium_follow(&r, -1) == &r.points[0]);
	CHECK(raydium_points_len(st) == RAYDIUM_POINTS_LEN);

	st[1] = 1;
	point(pts, 0, 5, 12, 370, 1, 1);
	raydium_parse(st, pts, 0, &r);
	CHECK(r.count == 1 && !raydium_follow(&r, 3) && raydium_follow(&r, 5) == &r.points[0]);

	st[1] = 0;
	raydium_parse(st, pts, 0, &r);
	CHECK(r.fresh && !r.bad && r.count == 0 && !raydium_follow(&r, -1));
	CHECK(raydium_points_len(st) == 0);

	st[1] = RAYDIUM_MAX_POINTS + 1;
	raydium_parse(st, pts, 0, &r);
	CHECK(r.fresh && r.bad && r.count == 0);
	CHECK(raydium_points_len(st) == 0);

	st[0] = 0;
	raydium_parse(st, pts, 1, &r);
	CHECK(r.palm && !r.fresh && r.count == 0);
	st[0] = 1;
	st[1] = 1;
	raydium_parse(st, pts, 1, &r);
	CHECK(r.palm && r.fresh && r.count == 1);
	raydium_parse(st, pts, 2, &r);
	CHECK(!r.palm);

	CHECK(raydium_scale(0, 390, 390) == 0);
	CHECK(raydium_scale(195, 390, 390) == 195);
	CHECK(raydium_scale(389, 390, 390) == 389);
	CHECK(raydium_scale(390, 390, 390) == 389);
	CHECK(raydium_scale(195, 390, 454) == 227);
	CHECK(raydium_scale(1000, 2000, 400) == 200);

	uint8_t page[RAYDIUM_PAGE_LEN];
	raydium_page(RAYDIUM_PAGE_0, page);
	CHECK(page[0] == 0x0a && page[1] == 0x00);
	raydium_page(RAYDIUM_PAGE_PDA, page);
	CHECK(page[0] == 0x0a && page[1] == 0x0a);

	uint8_t cfg[RAYDIUM_PDA_CFG_LEN];
	raydium_pda_cfg(RAYDIUM_CHECK_I2C_ADDR, RAYDIUM_PDA_ENABLE, cfg);
	CHECK(cfg[0] == 0x09 && cfg[1] == 0x09 && cfg[2] == 0x00 && cfg[3] == 0x50 &&
	      cfg[4] == 0x80);
	CHECK((uint8_t)RAYDIUM_CHECK_I2C_ADDR == 0xbc);

	uint8_t addr[RAYDIUM_PDA_ADDR_LEN];
	raydium_pda_addr(RAYDIUM_CORE_ADDR,
			 RAYDIUM_PDA_ENABLE | RAYDIUM_PDA2_DISABLE | RAYDIUM_PDA_WORD, addr);
	CHECK(addr[0] == 0x00 && addr[1] == 0x00 && addr[2] == 0x50 && addr[3] == 0xe0);
	CHECK((uint8_t)RAYDIUM_CORE_ADDR == 0x0c);

	const uint8_t fw[4] = { 0x01, 0x02, 0x03, 0x04 };
	CHECK(raydium_fw_version(fw) == 0x01020304);

	struct raydium_wake w = { 0 };
	CHECK(raydium_wake_irq(&w, 0xfffffe00));
	CHECK(!raydium_wake_irq(&w, 0xfffffe10));
	CHECK(!raydium_wake_irq(&w, 0xfffffe10 + RAYDIUM_TAP_QUIET_MS - 1));
	CHECK(!raydium_wake_irq(&w, 0x300));
	CHECK(raydium_wake_irq(&w, 0x300 + RAYDIUM_TAP_QUIET_MS));
	CHECK(w.interrupts == 5 && w.taps == 2);

	if (failures)
		printf("%d failures\n", failures);
	else
		printf("raydium: all passed\n");
	return failures != 0;
}
