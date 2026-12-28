/* The eMMC card code on the host, on a host controller that plays a
 * card: the init sequence gets to a ready card, a disk with the old
 * partition table, laid out as minnow's, gives the partitions the
 * board names, and one with a GPT laid out as rinato's PIT puts the
 * store in RAMDISK1 only where and while it may. An image of a real disk
 * can be given to scan instead. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "lib/crc32.h"
#include "storage/emmc.h"
#include "storage/emmc_host.h"
#include "storage/storage.h"

#define SECTORS 7733248u
#define KEPT    192

/* The names minnow's board table gives its partitions. */
static const char *const names[] = {
	"",         "mbm",  "", "ebr", "cdt",    "pds",   "utags",     "logo",     "boot",
	"recovery", "misc", "", "",    "system", "cache", "customize", "userdata",
};
static const struct board disk_board = { .part_names = names, .part_count = ARRAY_SIZE(names) };
const struct board *board = &disk_board;
bool board_assumed;

static uint32_t t_ms, delayed;

uint32_t time_ms(void)
{
	return t_ms++;
}

void delay_ms(uint32_t ms)
{
	delayed += ms;
	t_ms += ms;
}

static char last_log[256], last_switch[256];

void log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(last_log, sizeof last_log, fmt, ap);
	va_end(ap);
	if (strstr(last_log, "refused ext_csd"))
		strcpy(last_switch, last_log);
}

static FILE *image;
static uint8_t ext_csd[512];

/* The sectors the made-up disk has anything in. */
static struct {
	uint32_t lba;
	uint8_t data[512];
} kept[KEPT];

static unsigned nkept;
static unsigned width, open_drain_calls;

static unsigned write_polls, polls_left;
static bool refuse_switches;
/* CMD13s to lose, and what its next answer has on top. */
static unsigned lose;
static uint32_t extra;
/* Power lost since the last CMD0, and the CID it answers with then. */
static bool reset_lost, unpowered;
static uint32_t cid0;
static unsigned sent_unpowered, power_offs;
static uint32_t off_at, off_for;
static unsigned flushes, flushed_at_off, notices;

static uint8_t *sector(uint32_t lba, bool make)
{
	for (unsigned i = 0; i < nkept; i++)
		if (kept[i].lba == lba)
			return kept[i].data;
	if (!make || nkept == KEPT)
		return NULL;
	kept[nkept].lba = lba;
	return kept[nkept++].data;
}

static void put32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[i] = (uint8_t)(v >> (8 * i));
}

static void entry(uint8_t *sec, unsigned i, uint8_t type, uint32_t first, uint32_t count)
{
	uint8_t *e = sec + 446 + 16 * i;
	e[4] = type;
	put32(e + 8, first);
	put32(e + 12, count);
	sec[510] = 0x55;
	sec[511] = 0xaa;
}

int emmc_host_init(struct emmc_info *card)
{
	card->clock_hz = 400000;
	card->power_control = true;
	memset(ext_csd, 0, sizeof ext_csd);
	put32(ext_csd + 212, SECTORS);
	ext_csd[33] = 1;
	return 0;
}

void emmc_host_power(bool on)
{
	if (!on) {
		flushed_at_off = flushes;
		power_offs++;
		reset_lost = true;
		off_at = t_ms;
	} else {
		off_for = t_ms - off_at;
	}
	unpowered = !on;
}

int emmc_host_send(struct emmc_cmd *c)
{
	memset(c->resp, 0, sizeof c->resp);
	if (unpowered) {
		sent_unpowered++;
		return -1;
	}
	switch (c->index) {
	case 0:
		reset_lost = false;
		break;
	case 2:
		c->resp[0] = cid0;
		break;
	case 5:
		if (reset_lost)
			return -1;
		c->resp[0] = 0x900;
		break;
	case 1:
		c->resp[0] = 0xc0ff8080;
		break;
	case 6:
		if (refuse_switches)
			extra |= BIT(7);
		flushes += (c->arg >> 16 & 0xff) == 32;
		notices += (c->arg >> 16 & 0xff) == 34;
		if (c->arg >> 24 == 3)
			ext_csd[c->arg >> 16 & 0xff] = (uint8_t)(c->arg >> 8);
		c->resp[0] = 0x900;
		break;
	case 8:
		memcpy(emmc_bounce, ext_csd, 512);
		c->resp[0] = 0x900;
		break;
	case 24:
	case 25:
		for (uint32_t i = 0; i < c->blocks; i++) {
			uint8_t *to = sector(c->arg + i, true);
			if (!to)
				return -1;
			memcpy(to, emmc_bounce + i * 512, 512);
		}
		polls_left = write_polls;
		c->resp[0] = 0x900;
		break;
	case 13:
		if (lose) {
			lose--;
			extra |= BIT(23);
			return -1;
		}
		c->resp[0] = (polls_left ? 0xe00 : 0x900) | extra;
		extra = 0;
		if (polls_left)
			polls_left--;
		break;
	case 17:
	case 18:
		for (uint32_t i = 0; i < c->blocks; i++) {
			uint8_t *to = emmc_bounce + i * 512, *from = sector(c->arg + i, false);
			memset(to, 0, 512);
			if (image) {
				fseeko(image, (off_t)(c->arg + i) * 512, SEEK_SET);
				if (fread(to, 1, 512, image) != 512)
					return -1;
			} else if (from)
				memcpy(to, from, 512);
		}
		c->resp[0] = 0x900;
		break;
	default:
		c->resp[0] = 0x900;
	}
	return 0;
}

int emmc_host_clock(uint32_t hz, uint32_t *actual)
{
	*actual = hz;
	return 0;
}

void emmc_host_open_drain(bool on)
{
	open_drain_calls++;
}

void emmc_host_high_speed(void)
{
}

unsigned emmc_host_get_max_width(void)
{
	return 8;
}

void emmc_host_set_width(unsigned bits)
{
	width = bits;
}

int emmc_host_rest(bool on)
{
	return 0;
}

static void check(bool ok, const char *what)
{
	if (!ok) {
		printf("emmc_test: %s\n", what);
		exit(1);
	}
}

static void expect(const char *name, uint32_t first, uint32_t count)
{
	uint32_t f, c;
	check(!emmc_part_find(name, &f, &c), name);
	check(f == first && c == count, name);
}

/* Three primaries and an extended partition from 3072 with its links
 * in the sectors after that, each naming the next by its number. */
static void minnow_disk(void)
{
	static const uint32_t part[][2] = {
		{ 4096, 1024 },       { 5120, 8192 },     { 13312, 3072 },    { 16384, 2048 },
		{ 18432, 32768 },     { 51200, 32768 },   { 83968, 1024 },    { 84992, 1024 },
		{ 86016, 16384 },     { 102400, 524288 }, { 626688, 524288 }, { 1150976, 262144 },
		{ 1413120, 6320128 },
	};
	uint8_t *mbr = sector(0, true);
	entry(mbr, 0, 0x83, 256, 256);
	entry(mbr, 1, 0x83, 1024, 1024);
	entry(mbr, 2, 0x83, 2048, 1024);
	entry(mbr, 3, 0x05, 3072, 7730176);
	for (unsigned k = 0; k < ARRAY_SIZE(part); k++) {
		uint8_t *ebr = sector(3072 + k, true);
		entry(ebr, 0, 0x83, part[k][0] - (3072 + k), part[k][1]);
		if (k + 1 < ARRAY_SIZE(part))
			entry(ebr, 1, 0x05, k + 1, 1);
	}
}

/* rinato's partition table. */
static const struct {
	const char *name;
	uint32_t first, count;
} pit[] = {
	{ "bota0", 8192, 8192 },           { "bota1", 16384, 8192 },
	{ "csa", 24576, 16384 },           { "param", 40960, 16384 },
	{ "boot", 57344, 16384 },          { "recovery", 73728, 16384 },
	{ "ramdisk1", 90112, 16384 },      { "ramdisk2", 106496, 16384 },
	{ "module", 122880, 32768 },       { "fota", 155648, 24576 },
	{ "system", 180224, 16384 },       { "csc", 196608, 131072 },
	{ "system-data", 327680, 262144 }, { "user", 589824, 5992448 },
	{ "rootfs", 6582272, 1048576 },
};

#define RAMDISK1 90112u

static void rinato_disk(void)
{
	nkept = 0;
	uint8_t *mbr = sector(0, true);
	memset(mbr, 0, 512);
	entry(mbr, 0, 0xee, 1, SECTORS - 1);
	uint8_t *ents[4];
	for (unsigned i = 0; i < 4; i++) {
		ents[i] = sector(2 + i, true);
		memset(ents[i], 0, 512);
	}
	for (unsigned i = 0; i < ARRAY_SIZE(pit); i++) {
		uint8_t *e = ents[i / 4] + (i % 4) * 128;
		e[0] = 0xa2;
		e[16] = (uint8_t)(i + 1);
		put32(e + 32, pit[i].first);
		put32(e + 40, pit[i].first + pit[i].count - 1);
		for (unsigned k = 0; pit[i].name[k]; k++)
			e[56 + 2 * k] = (uint8_t)pit[i].name[k];
	}
	uint8_t all[2048];
	for (unsigned i = 0; i < 4; i++)
		memcpy(all + 512 * i, ents[i], 512);
	uint8_t *h = sector(1, true);
	memset(h, 0, 512);
	memcpy(h, "EFI PART", 8);
	put32(h + 8, 0x10000);
	put32(h + 12, 92);
	put32(h + 24, 1);
	put32(h + 32, SECTORS - 1);
	put32(h + 40, 34);
	put32(h + 48, SECTORS - 34);
	put32(h + 72, 2);
	put32(h + 80, 16);
	put32(h + 84, 128);
	put32(h + 88, crc32(0, all, sizeof all));
	put32(h + 16, crc32(0, h, 92));
}

static bool store_reopen(void)
{
	check(!emmc_init(true) && !emmc_part_scan(), "rinato disk not scanned");
	return !store_open();
}

static void rinato_store(void)
{
	static const struct board rinato = { .store_part = { "ramdisk1", RAMDISK1, 16384 },
					     .userdata_part = "user" };
	static const struct board moved = { .store_part = { "ramdisk1", RAMDISK1 + 8, 16384 } };
	static const struct board stock = { 0 };
	static const uint8_t magic[4] = { 0x41, 0x45, 0x4b, 0x56 };
	static const uint8_t all[STORE_MIN_SIZE];
	uint8_t blk[512] = { 0 };
	rinato_disk();
	board = &rinato;
	check(!strcmp(emmc_get_write_partition(), "ramdisk1"), "the store is not in ramdisk1");
	check(store_reopen(), "no store in ramdisk1");
	expect("ramdisk1", RAMDISK1, 16384);
	expect("user", 589824, 5992448);
	expect("system-data", 327680, 262144);
	const struct store_info *store = store_get_info();
	check(store->writable && !strcmp(store->part, "ramdisk1") &&
		      store->segs[0].lba == RAMDISK1 && store->size == STORE_MIN_SIZE,
	      "a blank ramdisk1 is not taken");
	check(emmc_write(57344, 1, blk) == EMMC_REFUSED, "a write to BOOT went through");
	check(emmc_write(RAMDISK1 - 1, 2, blk) == EMMC_REFUSED,
	      "a write across ramdisk1's start went through");
	check(emmc_write(RAMDISK1 + 72, 1, blk) == EMMC_REFUSED,
	      "a write past the store went through");
	check(emmc_write(RAMDISK1 + 71, 2, blk) == EMMC_REFUSED,
	      "a write across the store's end went through");
	check(emmc_write(RAMDISK1 + 16383, 1, blk) == EMMC_REFUSED,
	      "a write to the partition's end went through");
	uint32_t first = 0;
	check(emmc_update_unlock("ROOTFS", 8, &first),
	      "the case of a partition's name was ignored");
	check(!emmc_update_unlock("rootfs", 8, &first) && first == 6582272,
	      "rootfs did not unlock");
	check(emmc_write(57344, 1, blk) == EMMC_REFUSED && !emmc_write(6582272, 1, blk) &&
		      emmc_write(6582272 + 8, 1, blk) == EMMC_REFUSED,
	      "unlocking rootfs did not unlock rootfs alone");
	emmc_update_lock();
	check(!emmc_write(RAMDISK1 + 40, 1, blk), "a write inside the store failed");
	check(!emmc_write(RAMDISK1, 72, all), "a write of the whole store failed");

	last_log[0] = 0;
	write_polls = 20;
	check(!emmc_write(RAMDISK1 + 64, 8, all) && !last_log[0], "a short busy was logged");
	write_polls = 200;
	check(!emmc_write(RAMDISK1 + 64, 8, all) && !polls_left,
	      "a write did not wait for a busy card");
	check(strstr(last_log, " took "), "a long busy was not logged");

	write_polls = 20;
	lose = 3;
	check(!emmc_write(RAMDISK1 + 64, 8, all), "three lost answers failed a write");
	lose = 4;
	check(emmc_write(RAMDISK1 + 64, 8, all), "a card that does not answer passed as written");
	write_polls = polls_left = 0;
	extra = 0;
	check(!emmc_write(RAMDISK1 + 64, 8, all), "no write after lost answers");
	extra = BIT(19);
	check(emmc_write(RAMDISK1 + 64, 8, all), "an error after a write was missed");
	check(!emmc_read(RAMDISK1, 1, blk), "no read after a failed write");

	write_polls = 100000;
	check(emmc_write(RAMDISK1 + 64, 8, all), "a card that stays busy passed as written");
	write_polls = polls_left = 0;
	check(!emmc_write(RAMDISK1 + 64, 8, all), "no write after a busy card");

	unsigned flushes_before = flushes;
	check(!emmc_flush() && flushes == flushes_before + 1, "the cache was not flushed");
	refuse_switches = true;
	check(emmc_flush(), "a refused flush passed as done");
	check(!emmc_sleep(true) && !emmc_sleep(false), "a refused flush kept the card awake");
	refuse_switches = false;
	extra = 0;
	polls_left = 5000;
	check(!emmc_flush(), "a flush of a few seconds failed");
	polls_left = 5000;
	check(emmc_sleep(true), "sleep waited longer for a busy card");
	polls_left = 100000;
	check(emmc_flush(), "a flush that never ends passed as done");
	polls_left = 0;

	uint8_t one[512];
	memset(one, 0x5a, sizeof one);
	memcpy(one, magic, sizeof magic);
	uint32_t gen = emmc_get_card()->generation;
	check(!emmc_sleep(true), "the card did not go to sleep");
	reset_lost = true;
	check(!store_write(0, one, sizeof one) && !memcmp(sector(RAMDISK1, false), one, 512),
	      "a write was lost to a card that lost power");
	check(emmc_get_card()->ready && emmc_get_card()->generation == gen && !reset_lost &&
		      emmc_get_card()->bus_width == 8,
	      "the card was not set up again in place");
	check(!emmc_write(RAMDISK1 + 1, 1, all) && emmc_write(57344, 1, blk) == EMMC_REFUSED,
	      "the guard changed over the setup");
	check(!emmc_sleep(true), "the card did not go to sleep again");
	reset_lost = true;
	cid0 = 0x1234;
	check(store_read(0, blk, sizeof blk) && !emmc_get_card()->ready &&
		      strstr(last_log, "another card"),
	      "another card was taken for the same");
	cid0 = 0;
	memset(sector(RAMDISK1, false), 0, 512);

	check(store_reopen(), "the card did not open again");
	gen = emmc_get_card()->generation;
	last_log[0] = 0;
	check(!emmc_sleep(true) && !store_read(0, blk, sizeof blk) && !last_log[0],
	      "a sleep and wake was logged");
	check(!emmc_sleep(true), "the card did not go to sleep before power off");
	flushes_before = flushes;
	check(emmc_flush() && flushes == flushes_before, "a sleeping card was asked to flush");
	unsigned flushed = flushes;
	check(!emmc_power_off() && unpowered && flushed_at_off > flushed && reset_lost,
	      "the card was powered off without flushing its cache");
	check(!emmc_power_off() && power_offs == 1, "the card was powered off twice");
	emmc_idle();
	check(!emmc_sleep(true) && emmc_get_next_ms() == UINT32_MAX && !sent_unpowered,
	      "an unpowered card was sent a command");
	check(!store_read(0, blk, sizeof blk) && !unpowered && !reset_lost && off_for >= 50,
	      "the card was not powered on for a read, 50 ms after power off");
	check(emmc_get_card()->ready && emmc_get_card()->generation == gen,
	      "the card was not set up in place after power off");
	check(!last_log[0], "a power off and on was logged");
	flushed = flushes;
	check(!emmc_power_off() && flushed_at_off > flushed,
	      "an awake card was powered off without flushing its cache");
	for (unsigned i = 0; i < 100; i++)
		time_ms();
	delayed = 0;
	check(!emmc_write(RAMDISK1 + 1, 1, all) && off_for >= 100 && delayed < 50 &&
		      !sent_unpowered,
	      "a write did not power the card on, or waited for nothing");
	check(!notices, "the card was sent a power off notification");

	refuse_switches = true;
	last_switch[0] = 0;
	check(!emmc_init(true) && strstr(last_switch, "refused"), "a refused setting was not said");
	refuse_switches = false;
	for (unsigned i = 0; i < 2000; i++)
		time_ms();
	check(!emmc_init(true) && emmc_get_next_ms() > 2900, "the card sleeps right after init");
	check(store_reopen(), "no store after init");

	memset(sector(RAMDISK1 + 5, true), 0x12, 512);
	check(store_reopen() && !store_get_info()->writable,
	      "ramdisk1 with other data in it was taken");
	memset(sector(RAMDISK1 + 5, false), 0, 512);
	memset(sector(RAMDISK1 + 71, true), 0x12, 512);
	check(store_reopen() && !store_get_info()->writable,
	      "other data at the store's end was missed");
	memset(sector(RAMDISK1 + 71, false), 0, 512);
	memset(sector(RAMDISK1 + 32, true), 0xff, 512);
	check(store_reopen() && !store_get_info()->writable, "a store of mixed blanks was taken");
	memcpy(sector(RAMDISK1 + 32, false), magic, 4);
	memset(sector(RAMDISK1, true), 0x12, 512);
	check(store_reopen() && store_get_info()->writable,
	      "the store was refused after a write to one slot was cut short");

	board = &moved;
	check(!store_reopen() && !store_get_info()->open,
	      "ramdisk1 elsewhere than expected was used");
	board = &stock;
	check(!strcmp(emmc_get_write_partition(), "cache"), "the store left cache");
	check(!store_reopen(), "a store without a cache partition");
	board = &disk_board;
}

int main(int argc, char **argv)
{
	if (argc > 1)
		check((image = fopen(argv[1], "rb")), "the image does not open");
	else
		minnow_disk();
	check(!emmc_init(true), "init failed");
	const struct emmc_info *card = emmc_get_card();
	check(card->ready && card->sectors == SECTORS && card->bus_width == 8 && width == 8 &&
		      card->clock_hz == 50000000,
	      "the card is not as set up");
	check(open_drain_calls == 2, "open drain not switched on and off");
	check(!emmc_part_scan(), "no partition table");
	check(emmc_part_get_count() == 16, "not 16 partitions");
	expect("p1", 256, 256);
	expect("mbm", 1024, 1024);
	expect("boot", 18432, 32768);
	expect("system", 102400, 524288);
	expect("cache", 626688, 524288);
	expect("userdata", 1413120, 6320128);
	uint32_t f, c;
	check(emmc_part_find("ebr", &f, &c), "the extended partition is listed");
	if (!image) {
		/* A link that points back, and one past the end, end the scan. */
		entry(sector(3072 + 5, false), 1, 0x05, 2, 1);
		check(emmc_part_scan() && !emmc_part_get_count(),
		      "a loop in the chain was followed");
		entry(sector(3072 + 5, false), 1, 0x05, 7730176, 1);
		check(emmc_part_scan() && !emmc_part_get_count(),
		      "a link outside the extended partition was followed");
		entry(sector(3072 + 5, false), 1, 0, 0, 0);
		entry(sector(3072 + 5, false), 0, 0x83, 0xfffff800u, 1024);
		check(emmc_part_scan() && !emmc_part_get_count(),
		      "a partition outside the extended partition was taken");
		rinato_store();
	}
	printf("emmc_test: ok\n");
	return 0;
}
