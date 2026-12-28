/* RM69090 ID and power mode decoding and OPPO Watch size detection:
 * both sizes read on time and a clock late, the 46 mm watch for an
 * unknown panel or one not read, and the touch controller agreeing or
 * not. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "board/board.h"
#include "detect.h"
#include "check.h"
#include "storage/storage.h"

const struct board board_beluga_mcu = {
	.name = "beluga",
	.panel = { .width = 402, .height = 476, .id = { 0x09, 0x80, 0x01 } }
};
const struct board board_beluga_mcu_41 = {
	.name = "beluga",
	.panel = { .width = 320, .height = 360, .id = { 0x01, 0x80, 0x01 } }
};

static char last[256];

int kv_get(const char *key, void *buf, unsigned size)
{
	return KV_NOT_FOUND;
}

int kv_set(const char *key, const void *val, unsigned len)
{
	return 0;
}

void log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(last, sizeof last, fmt, ap);
	va_end(ap);
}

static void reply(uint8_t raw[3][2], uint8_t a0, uint8_t a1, uint8_t b0, uint8_t b1, uint8_t c0,
		  uint8_t c1)
{
	raw[0][0] = a0, raw[0][1] = a1, raw[1][0] = b0, raw[1][1] = b1, raw[2][0] = c0,
	raw[2][1] = c1;
}

static void on_time(const uint8_t id[3], uint8_t raw[3][2])
{
	for (unsigned i = 0; i < 3; i++) {
		raw[i][0] = id[i];
		raw[i][1] = id[i];
	}
}

static void late(const uint8_t id[3], uint8_t raw[3][2])
{
	unsigned line = 0;
	for (unsigned i = 0; i < 3; i++) {
		raw[i][0] = (uint8_t)(line << 7 | id[i] >> 1);
		line = id[i] & 1;
		raw[i][1] = (uint8_t)(line ? 0xff : 0x00);
	}
}

static void late_one_byte(const uint8_t id[3], uint8_t raw[3][2])
{
	late(id, raw);
	for (unsigned i = 0; i < 3; i++)
		raw[i][1] = 0;
}

static void rm69090_id_tests(void)
{
	const uint8_t *id_46 = board_beluga_mcu.panel.id, *id_41 = board_beluga_mcu_41.panel.id;
	uint8_t raw[3][2];

	on_time(id_46, raw);
	CHECK(rm69090_match(raw, id_46) == RM69090_ON_TIME);
	CHECK(rm69090_match(raw, id_41) == RM69090_UNKNOWN);
	on_time(id_41, raw);
	CHECK(rm69090_match(raw, id_41) == RM69090_ON_TIME);
	CHECK(rm69090_match(raw, id_46) == RM69090_UNKNOWN);

	late(id_46, raw);
	CHECK(raw[0][0] == 0x04 && raw[1][0] == 0xc0 && raw[2][0] == 0x00);
	CHECK(rm69090_match(raw, id_46) == RM69090_LATE);
	CHECK(rm69090_match(raw, id_41) == RM69090_UNKNOWN);
	for (unsigned i = 0; i < 3; i++)
		CHECK(rm69090_byte(raw[i], RM69090_LATE) == id_46[i]);
	late(id_41, raw);
	CHECK(raw[0][0] == 0x00 && raw[1][0] == 0xc0 && raw[2][0] == 0x00);
	CHECK(rm69090_match(raw, id_41) == RM69090_LATE);
	CHECK(rm69090_match(raw, id_46) == RM69090_UNKNOWN);
	late_one_byte(id_46, raw);
	CHECK(rm69090_match(raw, id_46) == RM69090_LATE);
	CHECK(rm69090_match(raw, id_41) == RM69090_UNKNOWN);
	late_one_byte(id_41, raw);
	CHECK(rm69090_match(raw, id_41) == RM69090_LATE);
	CHECK(rm69090_match(raw, id_46) == RM69090_UNKNOWN);

	memset(raw, 0, sizeof raw);
	CHECK(rm69090_match(raw, id_46) == RM69090_UNKNOWN &&
	      rm69090_match(raw, id_41) == RM69090_UNKNOWN);
	memset(raw, 0xff, sizeof raw);
	CHECK(rm69090_match(raw, id_46) == RM69090_UNKNOWN &&
	      rm69090_match(raw, id_41) == RM69090_UNKNOWN);
	on_time((const uint8_t[]){ 0x00, 0x80, 0x00 }, raw);
	CHECK(rm69090_match(raw, id_46) == RM69090_UNKNOWN &&
	      rm69090_match(raw, id_41) == RM69090_UNKNOWN);
	CHECK(rm69090_match(raw, (const uint8_t[]){ 0, 0, 0 }) == RM69090_UNKNOWN);

	/* Power mode B4 read a clock late after DC's 01. */
	uint8_t mode[2] = { 0x80 | 0xb4 >> 1, 0x00 };
	CHECK((mode[0] & 0x14) != 0x14);
	CHECK(rm69090_byte(mode, RM69090_LATE) == 0xb4);
	mode[0] = mode[1] = 0xb4;
	CHECK(rm69090_byte(mode, RM69090_ON_TIME) == 0xb4);
	CHECK(rm69090_byte(mode, RM69090_UNKNOWN) == 0xb4);
}

int main(void)
{
	rm69090_id_tests();

	uint8_t raw[3][2];
	enum rm69090_framing f;

	reply(raw, 0x09, 0x09, 0x80, 0x80, 0x01, 0x01);
	CHECK(board_by_panel_id(raw, &f) == &board_beluga_mcu && f == RM69090_ON_TIME);
	board = &board_beluga_mcu_41;
	CHECK(board_detect_panel(raw) == RM69090_ON_TIME && board == &board_beluga_mcu);
	CHECK(strstr(last, "beluga by panel ID, id 09 80 01 on time"));

	reply(raw, 0x01, 0x01, 0x80, 0x80, 0x01, 0x01);
	CHECK(board_detect_panel(raw) == RM69090_ON_TIME && board == &board_beluga_mcu_41);
	CHECK(strstr(last, "beluga by panel ID, id 01 80 01 on time"));

	/* Late: as the 46 mm watch read it at 48 MHz, a byte at a time,
	 * and with the second bytes. */
	reply(raw, 0x04, 0x00, 0xc0, 0x00, 0x00, 0x00);
	CHECK(board_detect_panel(raw) == RM69090_LATE && board == &board_beluga_mcu);
	CHECK(strstr(last, "id 09 80 01 a bit late"));
	reply(raw, 0x04, 0xff, 0xc0, 0x00, 0x00, 0xff);
	CHECK(board_detect_panel(raw) == RM69090_LATE && board == &board_beluga_mcu);
	reply(raw, 0x00, 0x00, 0xc0, 0x00, 0x00, 0x00);
	CHECK(board_detect_panel(raw) == RM69090_LATE && board == &board_beluga_mcu_41);
	CHECK(strstr(last, "beluga by panel ID, id 01 80 01 a bit late"));
	reply(raw, 0x00, 0xff, 0xc0, 0x00, 0x00, 0xff);
	CHECK(board_detect_panel(raw) == RM69090_LATE && board == &board_beluga_mcu_41);

	/* Unknown, failed and skipped reads give the 46 mm watch. */
	reply(raw, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00);
	board = &board_beluga_mcu_41;
	CHECK(!board_by_panel_id(raw, &f) && f == RM69090_UNKNOWN);
	CHECK(board_detect_panel(raw) == RM69090_UNKNOWN && board == &board_beluga_mcu);
	CHECK(strstr(last, "beluga by nothing, unknown panel ID, id 00 80 00 unknown"));
	memset(raw, 0, sizeof raw);
	board = &board_beluga_mcu_41;
	CHECK(board_detect_panel(raw) == RM69090_UNKNOWN && board == &board_beluga_mcu);
	memset(raw, 0xff, sizeof raw);
	CHECK(board_detect_panel(raw) == RM69090_UNKNOWN && board == &board_beluga_mcu);
	board = &board_beluga_mcu_41;
	CHECK(!board_by_panel_id(NULL, &f) && f == RM69090_UNKNOWN);
	CHECK(board_detect_panel(NULL) == RM69090_UNKNOWN && board == &board_beluga_mcu);
	CHECK(strstr(last, "beluga by nothing, panel not read"));

	/* The touch controller's word on it: logged, the board kept. */
	struct tma525_sysinfo s46 = { .res_x = 476, .res_y = 402 },
			      s41 = { .res_x = 320, .res_y = 360 },
			      other = { .res_x = 368, .res_y = 448 };
	CHECK(board_by_touch(&s46) == &board_beluga_mcu &&
	      board_by_touch(&s41) == &board_beluga_mcu_41 && !board_by_touch(&other));
	reply(raw, 0x04, 0x00, 0xc0, 0x00, 0x00, 0x00);
	board_detect_panel(raw);
	board_check_touch(&s46);
	CHECK(board == &board_beluga_mcu && strstr(last, "touch 476x402 agrees with beluga"));
	board_check_touch(&s41);
	CHECK(board == &board_beluga_mcu &&
	      strstr(last,
		     "warning: touch 320x360 fits the 320x360 panel, keeping 402x476 by panel ID"));
	board_check_touch(&other);
	CHECK(board == &board_beluga_mcu && strstr(last, "fits neither size"));

	if (failures)
		printf("beluga_mcu_detect_test: %d failures\n", failures);
	else
		printf("beluga_mcu_detect_test: ok\n");
	return failures != 0;
}
