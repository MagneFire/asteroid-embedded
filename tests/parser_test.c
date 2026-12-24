/* Host tests of the parsers that take bytes from outside the firmware:
 * the phone's notification, weather and media writes, the key/value
 * slots and ext4 structures read from the eMMC. Built with the address
 * and undefined behaviour sanitizers, each gets known cases and then
 * random or mutated input, so an out-of-bounds access fails the test
 * even where the parsed result looks fine. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "asteroid.h"
#include "lib/utf8.h"
#include "notify/notify.h"
#include "weather/weather.h"
#include "media/media.h"
#include "storage/storage.h"
#include "check.h"

static uint32_t rng = 1;

static uint32_t rnd(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

uint32_t rtc_read(void)
{
	return 1000;
}

int bt_gatt_media_command(const uint8_t *v, unsigned n)
{
	return 0;
}

static uint8_t store[2 * KV_SLOT_SIZE];
static struct store_info info = { .open = true, .writable = true, .size = sizeof store };
static struct emmc_info card;

static int open_result;

int store_open(void)
{
	return open_result;
}

const struct store_info *store_info(void)
{
	return &info;
}

int store_read(uint32_t off, void *buf, uint32_t len)
{
	if (off > sizeof store || len > sizeof store - off)
		return -1;
	memcpy(buf, store + off, len);
	return 0;
}

/* With flash set, a write erases its slot first, as the flash store does,
 * and with cut_at set the write that many writes on is cut short after
 * cut bytes. */
static bool flash;
static int cut_at = -1;
static uint32_t cut;
/* With nested set, a handler stops the write and tries three of its
 * own. */
static bool nested;
static int nested_set, nested_del, nested_wipe;

int store_write(uint32_t off, const void *buf, uint32_t len)
{
	if (off > sizeof store || len > sizeof store - off)
		return -1;
	if (nested) {
		nested = false;
		nested_set = kv_set("handler", "1", 1);
		nested_del = kv_del("weather");
		nested_wipe = kv_wipe(NULL, 0);
	}
	if (flash)
		memset(store + off, 0xff, KV_SLOT_SIZE);
	if (cut_at >= 0 && !cut_at--) {
		memcpy(store + off, buf, cut < len ? cut : len);
		return -1;
	}
	memcpy(store + off, buf, len);
	return 0;
}

const struct emmc_info *emmc_card(void)
{
	return &card;
}

static uint8_t *disk;
static uint32_t disk_sectors;

int emmc_read(uint32_t lba, uint32_t n, void *buf)
{
	if (lba > disk_sectors || n > disk_sectors - lba)
		return -1;
	memcpy(buf, disk + (size_t)lba * EMMC_BLOCK, (size_t)n * EMMC_BLOCK);
	return 0;
}

uint32_t crc32(uint32_t crc, const void *buf, uint32_t n)
{
	const uint8_t *p = buf;
	crc = ~crc;
	while (n--) {
		crc ^= *p++;
		for (int k = 0; k < 8; k++)
			crc = (crc >> 1) ^ (0xedb88320u & -(crc & 1));
	}
	return ~crc;
}

static void feed(const char *s)
{
	notify_feed((const uint8_t *)s, (unsigned)strlen(s));
}

static void test_notify(void)
{
	feed("<insert><id>7</id><an>Mail</an><su>Hi &amp; bye</su><bo>Body</bo></insert>");
	CHECK(notify_count() == 1);
	CHECK(!strcmp(notify_get(0)->summary, "Hi & bye"));
	feed("<insert><id>7</id><an>Ma");
	feed("il</an><su>Again</su></insert>");
	CHECK(notify_count() == 1 && !strcmp(notify_get(0)->summary, "Again"));
	feed("<removed><id>7</id></removed>");
	CHECK(notify_count() == 0);
	feed("<insert><id>5</id><pn>com.example</pn></insert>");
	CHECK(notify_count() == 0);

	char big[600];
	memset(big, 'x', sizeof big);
	memcpy(big + sizeof big - 4, "\xd0\x9f\xd1", 3);
	big[sizeof big - 1] = 0;
	char msg[800];
	snprintf(msg, sizeof msg, "<insert><id>-3</id><bo>%s</bo></insert>", big);
	feed(msg);
	CHECK(notify_count() == 1 && strlen(notify_get(0)->body) == sizeof notify_get(0)->body - 1);
	CHECK(notify_get(0)->id == -3);
	notify_dismiss(-3);

	feed("<insert><id>4</id><su>&#20013;&#x1F600;&#X41;&#0;&#xD800;&#x110000;&#;&#65</su>"
	     "</insert>");
	CHECK(!strcmp(notify_get(0)->summary, "\xe4\xb8\xad\xf0\x9f\x98\x80"
					      "A&#0;&#xD800;&#x110000;&#;&#65"));
	memset(big, 'x', 92);
	strcpy(big + 92, "&#x1F600;");
	snprintf(msg, sizeof msg, "<insert><id>4</id><su>%s</su></insert>", big);
	feed(msg);
	CHECK(strlen(notify_get(0)->summary) == 92);
	memset(big, 'x', 93);
	strcpy(big + 93, "&#233;xxxx");
	snprintf(msg, sizeof msg, "<insert><id>4</id><su>%s</su></insert>", big);
	feed(msg);
	CHECK(strlen(notify_get(0)->summary) == 95 &&
	      !strcmp(notify_get(0)->summary + 93, "\xc3\xa9"));
	notify_dismiss(4);

	static char huge[4000];
	char *w = huge + sprintf(huge, "<insert><pn>org.chat</pn><id>12</id><an>Chat</an>"
				       "<su>Long one</su><bo>");
	for (int i = 0; i < 600; i++)
		w += sprintf(w, i % 3 ? "\xe2\x82\xac" : "&#x1F600;");
	strcpy(w, "</bo><vb>strong</vb></insert>");
	for (size_t i = 0, l = strlen(huge); i < l; i += 20)
		notify_feed((const uint8_t *)huge + i, (unsigned)(l - i < 20 ? l - i : 20));
	const struct notification *nb = notify_get(0);
	CHECK(notify_count() == 1 && nb->id == 12 && !strcmp(nb->app, "Chat"));
	CHECK(!strcmp(nb->summary, "Long one") && !strcmp(nb->package, "org.chat"));
	CHECK(!strcmp(nb->vibrate, "strong") && strlen(nb->body) > 300);
	CHECK(utf8_cut(nb->body, (unsigned)strlen(nb->body)) == strlen(nb->body));

	w = huge + sprintf(huge, "<insert><su>");
	memset(w, 'y', 3000);
	strcpy(w + 3000, "</su><id>13</id><an>Big</an><bo>After</bo></insert>");
	feed(huge);
	nb = notify_get(1);
	CHECK(notify_count() == 2 && nb->id == 13 && !strcmp(nb->app, "Big"));
	CHECK(!strcmp(nb->body, "After") && strlen(nb->summary) == sizeof nb->summary - 1);
	feed("<removed><id>12</id></removed><removed><id>13</id></removed>");
	CHECK(notify_count() == 0);

	feed("<insert><id>8</id><su>Later</su></insert>");
	feed("<insert><id>9</id><su>Gone</su></insert>");
	uint32_t seq = notify_get(1)->seq;
	notify_snooze(8, 1600);
	notify_snooze(9, 1600);
	CHECK(notify_count() == 0);
	feed("<removed><id>9</id></removed>");
	notify_tick(1599);
	CHECK(notify_count() == 0);
	notify_tick(1600);
	CHECK(notify_count() == 1 && notify_get(0)->id == 8 && notify_get(0)->time == 1600);
	CHECK(notify_get(0)->seq > seq && !strcmp(notify_get(0)->summary, "Later"));
	notify_dismiss_all();
	CHECK(notify_count() == 0);

	for (int i = 0; i <= SNOOZE_MAX; i++) {
		snprintf(msg, sizeof msg, "<insert><id>%d</id><su>n</su></insert>", i);
		feed(msg);
		notify_snooze(i, 1600);
	}
	CHECK(notify_count() == 1 && notify_get(0)->id == 0);
	notify_tick(1600);
	CHECK(notify_count() == SNOOZE_MAX + 1 && notify_get(1)->id == 1);
	notify_dismiss_all();

	for (int i = 0; i < 25; i++) {
		snprintf(msg, sizeof msg, "<insert><id>%d</id><su>n</su></insert>", i);
		feed(msg);
	}
	CHECK(notify_count() == NOTIFY_MAX);

	static const char *const parts[] = { "<insert>", "</insert>", "<removed>", "</removed>",
					     "<id>",     "</id>",     "<su>",      "</su>",
					     "<bo>",     "</bo>",     "&amp;",     "&",
					     "<",        ">",         "1",         "\xe2\x82",
					     "\xac",     "&quot" };
	for (int round = 0; round < 20000; round++) {
		uint8_t p[300];
		unsigned n = rnd() % sizeof p;
		for (unsigned i = 0; i < n;) {
			if (rnd() % 3) {
				const char *s = parts[rnd() % ARRAY_SIZE(parts)];
				unsigned l = (unsigned)strlen(s);
				if (l > n - i)
					l = n - i;
				memcpy(p + i, s, l);
				i += l;
			} else {
				p[i++] = (uint8_t)rnd();
			}
		}
		notify_feed(p, n);
	}
	for (unsigned i = 0; i < notify_count(); i++) {
		const struct notification *n = notify_get(i);
		CHECK(memchr(n->summary, 0, sizeof n->summary) &&
		      memchr(n->body, 0, sizeof n->body));
	}
}

static void test_weather_media(void)
{
	weather_write(0x8001, (const uint8_t *)"Usselo", 6);
	CHECK(!strcmp(weather_get()->city, "Usselo"));
	uint8_t ids[] = { 3, 32, 3, 33, 2, 0 };
	weather_write(0x8002, ids, sizeof ids);
	CHECK(weather_get()->days == 3 && weather_get()->id[0] == 800 &&
	      weather_get()->id[2] == 512);
	media_write(0x7001, (const uint8_t *)"Title", 5);
	media_write(0x7006, (const uint8_t *)"\xff", 1);
	CHECK(!strcmp(media_get()->title, "Title") && media_get()->volume == 100);
	uint32_t serial = media_serial();
	media_write(0x7001, (const uint8_t *)"Title", 5);
	media_write(0x7006, (const uint8_t *)"\x64", 1);
	CHECK(media_serial() == serial);
	media_write(0x7001, (const uint8_t *)"Titl", 4);
	CHECK(media_serial() != serial && !strcmp(media_get()->title, "Titl"));

	uint32_t seen = 0;
	CHECK(!media_take(&seen, false));
	media_write(0x7001, (const uint8_t *)"One", 3);
	media_write(0x7001, (const uint8_t *)"Two", 3);
	media_write(0x7004, (const uint8_t *)"\x01", 1);
	CHECK(!media_take(&seen, false) && seen != media_serial());
	CHECK(media_take(&seen, true) && !strcmp(media_get()->title, "Two"));
	CHECK(!media_take(&seen, true) && !media_take(&seen, false));
	media_write(0x7006, (const uint8_t *)"\x10", 1);
	CHECK(media_take(&seen, true) && !media_take(&seen, true));

	uint8_t long_text[100];
	memset(long_text, 'a', sizeof long_text);
	memcpy(long_text + 93, "\xf0\x9f\x8e\xb5", 4);
	media_write(0x7003, long_text, 97);
	CHECK(strlen(media_get()->artist) == 93);
	memcpy(long_text + 92, "\xe2\x99\xaa", 3);
	media_write(0x7003, long_text, 95);
	CHECK(strlen(media_get()->artist) == 95);
	memcpy(long_text + 61, "\xe4\xba\xac", 3);
	weather_write(0x8001, long_text, 64);
	CHECK(strlen(weather_get()->city) == 61);
	for (int round = 0; round < 20000; round++) {
		uint8_t p[200];
		unsigned n = rnd() % sizeof p;
		for (unsigned i = 0; i < n; i++)
			p[i] = (uint8_t)rnd();
		weather_write((uint16_t)(0x8000 + rnd() % 6), p, n);
		media_write((uint16_t)(0x7000 + rnd() % 8), p, n);
	}
	CHECK(weather_get()->days <= WEATHER_DAYS &&
	      memchr(weather_get()->city, 0, sizeof weather_get()->city));
}

static void test_kv(void)
{
	CHECK(kv_set("a", "1", 1) == 0);
	CHECK(kv_set("weather", "sunny", 5) == 0);
	char v[16] = { 0 };
	CHECK(kv_get("weather", v, sizeof v) == 5 && !memcmp(v, "sunny", 5));
	CHECK(kv_del("a") == 0 && kv_get("a", v, sizeof v) < 0);
	nested = true;
	CHECK(kv_set("b", "2", 1) == 0);
	CHECK(nested_set == -6 && nested_del == -6 && nested_wipe == -6);
	CHECK(kv_get("handler", v, sizeof v) < 0 && kv_get("weather", v, sizeof v) == 5 &&
	      kv_get("b", v, sizeof v) == 1);
	CHECK(kv_set("handler", "1", 1) == 0 && kv_del("handler") == 0 && kv_del("b") == 0);
	uint8_t val[KV_VALUE_MAX];
	memset(val, 7, sizeof val);
	for (int i = 0; i < 40; i++) {
		char key[KV_KEY_MAX + 1];
		snprintf(key, sizeof key, "key%d", i);
		kv_set(key, val, sizeof val);
	}
	static uint8_t good[sizeof store];
	memcpy(good, store, sizeof store);
	for (int round = 0; round < 3000; round++) {
		memcpy(store, good, sizeof store);
		for (int k = 1 + rnd() % 8; k; k--)
			store[rnd() % sizeof store] = (uint8_t)rnd();
		card.generation++;
		kv_get("weather", v, sizeof v);
		kv_set("x", "y", 1);
	}
}

static bool in_store(const char *s)
{
	size_t n = strlen(s);
	for (size_t i = 0; i + n <= sizeof store; i++)
		if (!memcmp(store + i, s, n))
			return true;
	return false;
}

static void kv_fill(void)
{
	memset(store, 0, sizeof store);
	card.generation++;
	CHECK(kv_set("bt.bonds", "secret-keys", 11) == 0);
	CHECK(kv_set("bt.addr", "123456", 6) == 0);
	CHECK(kv_set("steps", "many-steps", 10) == 0);
	CHECK(kv_set("events", "boot", 4) == 0);
	CHECK(kv_set("brightness", "x", 1) == 0);
}

static void test_kv_no_store(void)
{
	kv_fill();
	info.writable = false;
	CHECK(kv_set("x", "y", 1) == KV_NO_STORE);
	card.generation++;
	open_result = -45;
	CHECK(kv_set("x", "y", 1) == -1);
	info.why = "no such partition";
	CHECK(kv_set("x", "y", 1) == KV_NO_STORE);
	info.why = NULL;
	info.writable = true;
	open_result = 0;
}

static void test_kv_wipe(void)
{
	static const char *const keep[] = { "bt.addr", "events", "absent" };
	char v[16];
	flash = true;
	kv_fill();
	CHECK(kv_wipe(keep, 3) == 0);
	CHECK(kv_get("bt.addr", v, sizeof v) == 6 && !memcmp(v, "123456", 6));
	CHECK(kv_get("events", v, sizeof v) == 4);
	CHECK(kv_get("bt.bonds", v, sizeof v) < 0 && kv_get("steps", v, sizeof v) < 0 &&
	      kv_get("brightness", v, sizeof v) < 0);
	CHECK(!in_store("secret-keys") && !in_store("many-steps") && in_store("123456"));
	card.generation++;
	CHECK(kv_get("bt.addr", v, sizeof v) == 6 && kv_get("steps", v, sizeof v) < 0);
	CHECK(kv_set("steps", "1", 1) == 0 && kv_get("steps", v, sizeof v) == 1);
	CHECK(kv_wipe(NULL, 0) == 0 && kv_get("bt.addr", v, sizeof v) < 0 &&
	      kv_get("steps", v, sizeof v) < 0);

	/* A power cut anywhere in either write leaves a store that loads,
	 * with the kept keys; the old records can only come back from a cut
	 * in the first write before the kept records are all in. Only a
	 * failed first write is a failure, as after it the wiped records
	 * are the ones in use. */
	for (int at = 0; at < 2; at++)
		for (cut = 0; cut <= 1024; cut += 32) {
			kv_fill();
			cut_at = at;
			CHECK(at ? kv_wipe(keep, 3) == 1 && kv_get("bt.bonds", v, sizeof v) < 0 :
				   kv_wipe(keep, 3) < 0);
			cut_at = -1;
			card.generation++;
			CHECK(kv_get("bt.addr", v, sizeof v) == 6 &&
			      kv_get("events", v, sizeof v) == 4);
			int bonds = kv_get("bt.bonds", v, sizeof v);
			CHECK(at || cut >= 64 ? bonds < 0 : bonds == 11);
			CHECK(kv_set("x", "y", 1) == 0);
		}
	flash = false;
}

static void list_fn(const char *name, unsigned len, uint32_t ino, unsigned type, void *ctx)
{
	(*(unsigned *)ctx)++;
}

static void walk_fs(bool expect)
{
	static struct ext4 fs;
	struct ext4_inode in;
	static uint8_t buf[70000];
	int r = ext4_open_lba(&fs, "test", 0, disk_sectors);
	if (expect)
		CHECK(r == 0);
	if (r)
		return;
	r = ext4_lookup(&fs, "/etc/asteroid/machine.conf", &in);
	if (expect)
		CHECK(r == 0 && in.size == 9);
	if (!r && in.size <= sizeof buf) {
		r = ext4_read(&fs, &in, 0, buf, (uint32_t)in.size);
		if (expect)
			CHECK(r == 9 && !memcmp(buf, "sturgeon\n", 9));
	}
	r = ext4_lookup(&fs, "/usr/link", &in);
	if (expect)
		CHECK(r == 0 && in.size == 9);
	if (!ext4_lookup(&fs, "/usr/share/big.txt", &in)) {
		uint32_t n = in.size < sizeof buf ? (uint32_t)in.size : sizeof buf;
		r = ext4_read(&fs, &in, 0, buf, n);
		if (expect)
			CHECK(r == (int)n && n > 20000);
		ext4_read(&fs, &in, in.size / 2 + 1, buf, 1000);
	} else if (expect) {
		CHECK(!"big.txt");
	}
	unsigned entries = 0;
	if (!ext4_lookup(&fs, "/dir", &in)) {
		ext4_list(&fs, &in, list_fn, &entries);
		in.size = (uint64_t)1 << 40;
		if (expect)
			CHECK(ext4_list(&fs, &in, list_fn, &entries) < 0);
	}
	if (expect)
		CHECK(entries >= 60);
	ext4_lookup(&fs, "/dir/file-with-a-longer-name-42", &in);
	ext4_lookup(&fs, "/nope/../etc//asteroid/./machine.conf", &in);
	for (uint32_t ino = 1; ino < 40; ino++)
		if (!ext4_read_inode(&fs, ino, &in)) {
			uint64_t pblk, count;
			uint32_t flags;
			ext4_map(&fs, &in, 0, &pblk, &count, &flags);
			ext4_read(&fs, &in, 0, buf, 4096);
		}
}

static void test_ext4(const char *image)
{
	FILE *f = fopen(image, "rb");
	CHECK(f);
	if (!f)
		return;
	static uint8_t good[1 << 20];
	size_t n = fread(good, 1, sizeof good, f);
	fclose(f);
	disk = malloc(n);
	disk_sectors = (uint32_t)(n / EMMC_BLOCK);
	memcpy(disk, good, n);
	walk_fs(true);
	for (int round = 0; round < 4000; round++) {
		memcpy(disk, good, n);
		for (int k = 1 + rnd() % 16; k; k--) {
			uint32_t at = rnd() % 64 < 48 ? rnd() % 16384 : rnd() % (uint32_t)n;
			disk[at] = rnd() % 4 ? (uint8_t)rnd() :
					       (uint8_t)(disk[at] ^ (1u << (rnd() % 8)));
		}
		walk_fs(false);
	}
	free(disk);
}

/* An ext2 volume (1 KiB blocks, block maps): a small file, and a 300 KiB
 * one whose blocks reach the double indirect block. */
static uint8_t big_byte(uint32_t i)
{
	return (uint8_t)((i * 7 + i / 1024) & 0xff);
}

static void test_ext2(const char *image)
{
	FILE *f = fopen(image, "rb");
	CHECK(f);
	if (!f)
		return;
	static uint8_t img[1 << 20];
	size_t n = fread(img, 1, sizeof img, f);
	fclose(f);
	disk = img;
	disk_sectors = (uint32_t)(n / EMMC_BLOCK);
	static struct ext4 fs;
	struct ext4_inode in;
	char text[24] = { 0 };
	CHECK(ext4_open_lba(&fs, "ext2", 0, disk_sectors) == 0);
	CHECK(ext4_lookup(&fs, "bluetooth/bdaddr.txt", &in) == 0 && in.size == 18);
	CHECK(ext4_read(&fs, &in, 0, text, 18) == 18 && !memcmp(text, "5c:31:3e:eb:d5:24\n", 18));
	CHECK(ext4_lookup(&fs, "big.bin", &in) == 0 && in.size == 300 * 1024);
	static const uint32_t at[] = {
		0, 11 * 1024 + 1000, 12 * 1024, 200 * 1024 + 3, 268 * 1024 + 5, 300 * 1024 - 16
	};
	for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
		uint8_t b[16];
		CHECK(ext4_read(&fs, &in, at[i], b, sizeof b) == (int)sizeof b);
		for (unsigned k = 0; k < sizeof b; k++)
			CHECK(b[k] == big_byte(at[i] + k));
	}
	disk = NULL;
}

int main(int argc, char **argv)
{
	test_notify();
	test_weather_media();
	test_kv();
	test_kv_no_store();
	test_kv_wipe();
	test_ext4(argc > 1 ? argv[1] : "build/host/small.ext4");
	test_ext2(argc > 2 ? argv[2] : "build/host/small.ext2");
	if (failures)
		return 1;
	printf("parser_test: ok\n");
	return 0;
}
