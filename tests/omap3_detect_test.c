#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "check.h"
#include "lib/bytes.h"
#include "log.h"

#define PANEL "panel_minnow.panel_param="
#define LIT   PANEL "3#0528916#081214"

const struct board board_minnow = { .name = "minnow", .compatible = "mot,omap3-minnow" };

static uint32_t tree[256], copy[256];

static uint32_t swap32(uint32_t value)
{
	return __builtin_bswap32(value);
}

static uint32_t *add_prop(uint32_t *next, uint32_t name, const void *value, uint32_t len)
{
	*next++ = swap32(3);
	*next++ = swap32(len);
	*next++ = swap32(name);
	memcpy(next, value, len);
	return next + (len + 3) / 4;
}

static void make_tree(const char *args)
{
	static const char strings[] = "compatible\0bootargs\0mmi,powerup_reason";
	static const uint8_t powerup[4] = { 0, 0, 0x40, 0 };
	memset(tree, 0, sizeof tree);
	uint32_t *next = tree + 10;
	*next = swap32(1);
	next += 2;
	next = add_prop(next, 0, board_minnow.compatible, sizeof "mot,omap3-minnow");
	*next++ = swap32(1);
	memcpy(next, "chosen", 7);
	next += 2;
	next = add_prop(next, 11, args, (uint32_t)strlen(args) + 1);
	next = add_prop(next, 20, powerup, sizeof powerup);
	*next++ = swap32(2);
	*next++ = swap32(2);
	*next++ = swap32(9);
	uint32_t strings_at = (uint32_t)((uint8_t *)next - (uint8_t *)tree);
	memcpy(next, strings, sizeof strings);
	tree[0] = swap32(0xd00dfeed);
	tree[1] = swap32(strings_at + (uint32_t)sizeof strings);
	tree[2] = swap32(40);
	tree[3] = swap32(strings_at);
}

static bool is_lit(const char *args)
{
	make_tree(args);
	board_detect(0x1234, tree);
	return boot_is_panel_lit();
}

static void test_copy(const char *args)
{
	is_lit(args);
	char reason[48];
	snprintf(reason, sizeof reason, "%s", boot_get_reason());
	memset(copy, 0xa5, sizeof copy);
	CHECK(boot_copy_tree(copy) && boot_get_machtype() == 0x1234);
	uint32_t size = swap32(tree[1]);
	const uint8_t *from = (const uint8_t *)tree, *copied = (const uint8_t *)copy;
	unsigned changed = 0;
	for (uint32_t i = 0; i < size; i++)
		if (from[i] != copied[i]) {
			changed++;
			CHECK(copied[i] == '0' &&
			      !memcmp(copied + i - strlen(PANEL), PANEL, strlen(PANEL)));
		}
	CHECK(changed == (strstr(args, PANEL "3") ? 1 : 0) && copied[size] == 0xa5);

	board_detect(0x1234, copy);
	CHECK(!boot_is_panel_lit() && !board_assumed && !strcmp(boot_get_reason(), reason));
	memset(tree, 0, sizeof tree);
	CHECK(boot_copy_tree(tree) && !memcmp(tree, copy, size));
}

int main(void)
{
	CHECK(is_lit(LIT " androidboot.bootreason=reboot"));
	CHECK(!is_lit(PANEL "0#0528916#081214"));
	CHECK(!is_lit("androidboot.bootreason=reboot"));

	test_copy("androidboot.bootreason=reboot " LIT " androidboot.hwrev=0x9");
	test_copy(LIT);
	test_copy("androidboot.bootreason=reboot " PANEL " androidboot.hwrev=0x9");
	test_copy(PANEL);
	test_copy("androidboot.bootreason=watchdog");

	board_detect(0, NULL);
	CHECK(board_assumed && !boot_copy_tree(copy));
	board_assumed = false;
	printf("omap3_detect_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
