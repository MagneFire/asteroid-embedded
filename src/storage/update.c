/* Flashes a pushed image, and puts the old one back on failure. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "board/drivers.h"
#include "console/console.h"
#include "lib/crc32.h"
#include "bootimg.h"
#include "emmc.h"
#include "update.h"
#include "usb/adb.h"

#define BATTERY_MIN 25u

static const struct bootimg_want any_target = {
	.kernel_addr = BOOT_KERNEL_ADDR,
	.ramdisk_addr = BOOT_RAMDISK_ADDR,
	.second_addr = BOOT_SECOND_ADDR,
	.tags_addr = BOOT_TAGS_ADDR,
	.kernel_max = BOOT_KERNEL_MAX,
	.zero_page = BOOT_ZERO_PAGE,
};

/* Only these may be flashed; a blocked one says why. */
static const struct target {
	const char *board, *partition;
	/* 0 for firmware that uses no tree. */
	unsigned trees;
	const char *blocked;
} targets[] = {
	{ "smelt", "boot", BOOTIMG_APPENDED, NULL },
	{ "minnow", "boot", BOOTIMG_APPENDED, NULL },
	/* A wrong image in tetra's boot partition takes its fastboot away. */
	{ "tetra", "boot", BOOTIMG_FIRST, "tetra has not started from its boot partition yet" },
	{ "rinato", "boot", 0, NULL },
	{ "beluga", "boot", BOOTIMG_APPENDED, NULL },
};

static const struct target *target(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(targets); i++)
		if (!strcmp(board->name, targets[i].board))
			return &targets[i];
	return NULL;
}

static const char wrong_token[] = "not the number update check gave for this image";

static const char *check_target(const struct target *allowed)
{
	if (!allowed)
		return "this watch has not started from its boot partition yet";
	if (allowed->blocked)
		return allowed->blocked;
	if (board_assumed)
		return "the watch was not recognised";
	return NULL;
}

static const char *find_partition(const struct target *allowed, struct update_info *info)
{
	if (!emmc_get_card()->ready && emmc_init(true))
		return "no eMMC";
	if (!emmc_part_get_count() && emmc_part_scan())
		return "no partition table";
	if (emmc_part_find(allowed->partition, &info->first, &info->part_blocks))
		return "no partition for the image";
	info->partition = allowed->partition;
	return NULL;
}

static const char *check_image(const struct target *allowed, const uint8_t *img, uint32_t len,
			       struct bootimg *boot)
{
	struct bootimg_want want = any_target;
	const char *why = check_target(allowed);
	if (why)
		return why;
	want.kernel_only = !allowed->trees;
	if ((why = bootimg_check(img, len, &want, boot)))
		return why;
	if (!allowed->trees && !bootimg_has_name(img, boot, board->compatible))
		return "not an image for this watch";
	if (allowed->trees && !bootimg_has_tree(img, boot, allowed->trees, board->compatible))
		return "no device tree for this watch";
	return NULL;
}

const char *update_check(const uint8_t *img, uint32_t len, struct update_info *info)
{
	const struct target *allowed = target();
	struct bootimg boot;
	const char *why;
	*info = (struct update_info){ 0 };
	if ((why = check_image(allowed, img, len, &boot)))
		return why;
	if ((why = find_partition(allowed, info)))
		return why;
	info->blocks = len / EMMC_BLOCK;
	if (info->blocks > info->part_blocks)
		return "larger than the partition";
	info->token = crc32(0, img, len);
	return NULL;
}

static uint8_t back[64 * EMMC_BLOCK];

static bool holds(uint32_t first, uint32_t blocks, const uint8_t *data)
{
	for (uint32_t i = 0; i < blocks;) {
		uint32_t part = blocks - i;
		if (part > sizeof back / EMMC_BLOCK)
			part = sizeof back / EMMC_BLOCK;
		if (emmc_read(first + i, part, back) ||
		    memcmp(back, data + i * EMMC_BLOCK, part * EMMC_BLOCK))
			return false;
		i += part;
	}
	return true;
}

static bool write_checked(uint32_t first, uint32_t blocks, const uint8_t *data)
{
	int ret = emmc_write(first, blocks, data);
	if (!ret)
		ret = emmc_flush();
	if (!ret && holds(first, blocks, data))
		return true;
	log_printf("update: %lu blocks at %lu not written (%d)\n", blocks, first, ret);
	return false;
}

/* The first block has the header, so without it a cut-off write leaves no image. */
static bool replace(const struct update_info *info, const uint8_t *data)
{
	static const uint8_t blank[EMMC_BLOCK];
	if (!write_checked(info->first, 1, blank))
		return false;
	if (write_checked(info->first + 1, info->blocks - 1, data + EMMC_BLOCK) &&
	    write_checked(info->first, 1, data))
		return true;
	write_checked(info->first, 1, blank);
	return false;
}

enum update_result update_flash(const uint8_t *img, uint32_t len, uint32_t token, uint8_t *old,
				const char **why)
{
	struct update_info u;
	if ((*why = update_check(img, len, &u)))
		return UPDATE_REFUSED;
	if (token != u.token) {
		*why = wrong_token;
		return UPDATE_REFUSED;
	}
	if (!batt_has_cable() && batt_get_percent() < BATTERY_MIN) {
		*why = "battery too low without a charger";
		return UPDATE_REFUSED;
	}
	if (emmc_read(u.first, u.blocks, old)) {
		*why = "the partition does not read";
		return UPDATE_REFUSED;
	}
	if (!memcmp(old, img, len))
		return UPDATE_SAME;
	if (emmc_flush()) {
		*why = "the card does not flush its cache";
		return UPDATE_REFUSED;
	}
	uint32_t first;
	enum update_result result = UPDATE_DONE;
	if (emmc_update_unlock(u.partition, u.blocks, &first) || first != u.first) {
		*why = "the write guard refused";
		result = UPDATE_REFUSED;
	} else if (!replace(&u, img)) {
		log_printf("update: putting the old contents back\n");
		if (holds(u.first, u.blocks, old) || replace(&u, old)) {
			*why = bootimg_is_image(old) ?
				       "the image did not read back as written" :
				       "the image did not read back as written, and there was none before";
			result = UPDATE_ROLLED_BACK;
		} else {
			*why = "neither the new image nor the old contents read back";
			result = UPDATE_BROKEN;
		}
	}
	emmc_update_lock();
	return result;
}

const char *update_ram_boot(const uint8_t *img, uint32_t len, uint32_t token)
{
	struct bootimg boot;
	const char *why = check_image(target(), img, len, &boot);
	if (why)
		return why;
	if (token != crc32(0, img, len))
		return wrong_token;
	int ret = soc_ram_boot(img + boot.kernel);
	if (ret == -ENODEV)
		return "this SoC cannot start an image from RAM";
	return ret ? "the image could not be started" : NULL;
}

const char *update_read_base(uint8_t *base, uint32_t size, uint32_t crc)
{
	const struct target *allowed = target();
	struct update_info info;
	const char *why = check_target(allowed);
	if (!why)
		why = find_partition(allowed, &info);
	if (why)
		return why;
	if (!size || size % EMMC_BLOCK)
		return "not a whole number of blocks";
	if (size / EMMC_BLOCK > info.part_blocks)
		return "larger than the partition";
	if (emmc_read(info.first, size / EMMC_BLOCK, base))
		return "the partition does not read";
	wdt_feed();
	if (crc32(0, base, size) != crc)
		return "the partition holds another image";
	return NULL;
}

const char *update_read_installed(uint32_t max, uint32_t *size, uint32_t *crc)
{
	const struct target *allowed = target();
	struct bootimg_want want = any_target;
	struct update_info info;
	struct bootimg boot;
	const char *why = check_target(allowed);
	*size = *crc = 0;
	if (!why)
		why = find_partition(allowed, &info);
	if (why)
		return why;
	if (max / EMMC_BLOCK > info.part_blocks)
		max = info.part_blocks * EMMC_BLOCK;
	if (emmc_read(info.first, BOOTIMG_PAGE / EMMC_BLOCK, back))
		return "the partition does not read";
	want.kernel_only = !allowed->trees;
	if ((why = bootimg_check_header(back, max, &want, &boot)))
		return why;
	uint32_t len = bootimg_get_size(&boot, &want), sum = 0;
	if (len > max)
		return "larger than the partition";
	for (uint32_t offset = 0; offset < len;) {
		uint32_t part = len - offset;
		if (part > sizeof back)
			part = sizeof back;
		if (emmc_read(info.first + offset / EMMC_BLOCK, part / EMMC_BLOCK, back))
			return "the partition does not read";
		sum = crc32(sum, back, part);
		offset += part;
	}
	*size = len;
	*crc = sum;
	return NULL;
}

static bool parse_token(const char *number, uint32_t *token)
{
	const char *digit = number;
	*token = 0;
	for (; *digit; digit++) {
		unsigned value = *digit >= '0' && *digit <= '9' ? (unsigned)(*digit - '0') :
				 *digit >= 'a' && *digit <= 'f' ? (unsigned)(*digit - 'a' + 10) :
								  16;
		if (value == 16 || digit - number >= 8)
			return false;
		*token = *token << 4 | value;
	}
	return digit != number;
}

static struct adb_file *starting;

void update_cancel_ram_boot(void)
{
	if (starting)
		adb_fs_pin(starting, false);
	starting = NULL;
}

void update_command(const char *args, say_fn say)
{
	struct adb_file *f = adb_fs_find(ADB_STAGE_NAME);
	struct update_info u;
	const char *number = args;
	uint32_t token = 0;
	bool ram_boot = console_parse_word(&number, "ramboot");
	bool flash = !ram_boot && console_parse_word(&number, "flash");
	if ((ram_boot || flash) ? !parse_token(number, &token) : strcmp(args, "check") != 0) {
		say("usage: update check | flash <number from check> | ramboot <number from check>\n");
		return;
	}
	if (starting) {
		say("update: refused: an image is starting\n");
		return;
	}
	if (!f || !adb_fs_pin(f, true)) {
		say("update: push the image to %s first\n", ADB_STAGE_NAME);
		return;
	}
	const char *why;
	if (ram_boot) {
		why = update_ram_boot(f->data, f->size, token);
		if (!why) {
			say("update: starting the image from RAM\n");
			starting = f;
			return;
		}
	} else
		why = update_check(f->data, f->size, &u);
	if (why)
		say("update: refused: %s\n", why);
	else if (!flash)
		say("update: %lu bytes fit %s (%lu of %lu blocks at %lu), for %s: update flash %08lx\n",
		    f->size, u.partition, u.blocks, u.part_blocks, u.first, board->name, u.token);
	else
		switch (update_flash(f->data, f->size, token,
				     (uint8_t *)STAGE_BASE + STAGE_SIZE / 2, &why)) {
		case UPDATE_DONE:
			say("update: written and read back, reboot to start it\n");
			break;
		case UPDATE_SAME:
			say("update: %s holds this image already\n", u.partition);
			break;
		case UPDATE_REFUSED:
			say("update: refused: %s\n", why);
			break;
		case UPDATE_ROLLED_BACK:
			say("update: FAILED: %s; the old contents are back\n", why);
			break;
		case UPDATE_BROKEN:
			say("update: FAILED: %s. Do not reboot: the watch may not start. "
			    "Flash %s over fastboot\n",
			    why, u.partition);
			break;
		}
	adb_fs_pin(f, false);
}
