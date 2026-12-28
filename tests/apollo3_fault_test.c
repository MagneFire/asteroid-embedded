/* A fault's record in beluga's flash: its words, its slot in the tail
 * of a store page next to the real key/value records, and its way into
 * the event history at the next boot. Then the wait for the AP after a
 * fault, in the SWD box. */
#include <stdio.h>
#include <string.h>
#include "board/board.h"
#include "board/drivers.h"
#include "storage/storage.h"
#include "events.h"
#include "log.h"
#include "soc/apollo3/faultkeep.c"
#include "events.c"
#include "check.h"

static uint32_t test_box[SWD_BOX_SIZE / 4];
#define BOX_ADDR ((uintptr_t)test_box)
#include "soc/apollo3/swdbox.c"

/* The store's two pages. Programming only clears bits, as flash does. */
uint32_t fault_test_flash[STORE_FLASH_SIZE / 4];
static unsigned programs, erases;
static bool write_fails;

int flash_program(uint32_t addr, const uint32_t *words, uint32_t n)
{
	if (addr & 3 || addr < STORE_FLASH_BASE ||
	    addr + n * 4 > STORE_FLASH_BASE + STORE_FLASH_SIZE)
		return -1;
	programs++;
	for (uint32_t i = 0; i < n; i++)
		fault_test_flash[(addr - STORE_FLASH_BASE) / 4 + i] &= words[i];
	return 0;
}

static struct store_info info = { .open = true, .writable = true, .size = STORE_FLASH_SIZE };
static const struct emmc_info card = { .ready = true };

const struct emmc_info *emmc_get_card(void)
{
	return &card;
}

int store_open(void)
{
	return 0;
}

const struct store_info *store_get_info(void)
{
	return &info;
}

int store_read(uint32_t off, void *buf, uint32_t len)
{
	memcpy(buf, (uint8_t *)fault_test_flash + off, len);
	return 0;
}

const uint8_t *store_map(uint32_t off)
{
	return (const uint8_t *)fault_test_flash + off;
}

/* As store_flash.c: the page is erased, then the slot's blocks go in. */
int store_write(uint32_t off, const void *buf, uint32_t len)
{
	if (write_fails)
		return -1;
	erases++;
	memset((uint8_t *)fault_test_flash + off, 0xff, FLASH_PAGE);
	return flash_program(STORE_FLASH_BASE + off, buf, len / 4);
}

static uint32_t cfsr, hfsr, bfar, mmfar, fake_rtc = 1795502736u, fake_ms = 123456;

#define UP_INT 29

static const struct board test_board = { .ap_link = { .up_int = UP_INT } };
const struct board *board = &test_board;

/* The fault wait's side: the link's lines and staged frame, the burst,
 * the watchdog fed while the clock moves a ms a feed, and the AP's
 * ack after a number of feeds, 0 for never. */
static bool ap_normal, burst_on, up_int, staged_zero, raised_after_stage;
static unsigned feeds, ack_after;

void console_input(const char *buf, size_t n)
{
}

void console_attach(void (*out)(const char *s, size_t n, void *ctx), size_t (*room)(void *ctx),
		    void *ctx, bool echo)
{
}

void console_detach(void (*out)(const char *text, size_t len, void *ctx), void *ctx)
{
}

bool companion_is_ap_normal(void)
{
	return ap_normal;
}

/* The NOR as nor.c reads it: 4 MiB, each byte its offset's low bits. */
static unsigned nor_reads;

int nor_read(uint32_t off, void *buf, uint32_t len)
{
	nor_reads++;
	if (off > 0x400000 || len > 0x400000 - off)
		return -1;
	for (uint32_t i = 0; i < len; i++)
		((uint8_t *)buf)[i] = (uint8_t)(off + i);
	return 0;
}

void burst_leave(void)
{
	burst_on = false;
}

void ios_stage(const uint8_t *direct, unsigned dn, const uint8_t *fifo, unsigned fn)
{
	staged_zero = dn >= WIRE_HEADER && !fn;
	for (unsigned i = 0; i < dn; i++)
		staged_zero = staged_zero && !direct[i];
}

void gpio_set(unsigned n, unsigned v)
{
	if (n == UP_INT) {
		up_int = v;
		raised_after_stage = v && staged_zero && !burst_on;
	}
}

void wdt_feed(void)
{
	feeds++;
	fake_ms++;
	if (ack_after && feeds == ack_after)
		BOX->fault_ack = BOX->fault_seq;
}

uint32_t readl(uint32_t a)
{
	return a == SCB_CFSR  ? cfsr :
	       a == SCB_HFSR  ? hfsr :
	       a == SCB_BFAR  ? bfar :
	       a == SCB_MMFAR ? mmfar :
				0;
}

void writel(uint32_t v, uint32_t a)
{
}

const char build_id[] = "c664145b-dirty";

uint32_t rtc_read(void)
{
	return fake_rtc;
}

uint32_t time_ms(void)
{
	return fake_ms;
}

bool batt_has_cable(void)
{
	return false;
}

bool batt_is_on_usb(void)
{
	return false;
}

const char *boot_get_reason(void)
{
	return "software POI";
}

bool log_is_ring_lost(void)
{
	return true;
}

bool store_is_quiet(void)
{
	return true;
}

uint32_t store_get_quiet_wait_ms(void)
{
	return 0;
}

static char logged[4096];

void log_puts(const char *s)
{
	strncat(logged, s, sizeof logged - strlen(logged) - 1);
}

void log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(logged + strlen(logged), sizeof logged - strlen(logged), fmt, ap);
	va_end(ap);
}

static char said[4096];

static void say(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(said + strlen(said), sizeof said - strlen(said), fmt, ap);
	va_end(ap);
}

/* A reset: RAM starts over, the flash stays. */
static void reset(void)
{
	have = false;
	memset(rec, 0, sizeof rec);
	loaded = tried = unsaved = failed = false;
	history[0] = 0;
	logged[0] = 0;
	kv_load();
	fault_kept_load();
}

static unsigned count(const char *hay, const char *needle)
{
	unsigned n = 0;
	for (const char *p = hay; (p = strstr(p, needle)); p++)
		n++;
	return n;
}

static const char *stored_events(void)
{
	static char v[EVENTS_MAX + 1];
	int n = kv_get(KV_EVENTS, v, EVENTS_MAX);
	v[n > 0 ? n : 0] = 0;
	return v;
}

static unsigned marked_slots(void)
{
	struct fault_rec r;
	unsigned n = 0;
	for (unsigned i = 0; i < SLOTS; i++)
		n += decode(slot(i), &r) && slot(i)[W_DONE] != ERASED;
	return n;
}

static bool tails_erased(void)
{
	for (unsigned i = 0; i < SLOTS; i++)
		for (unsigned k = 0; k < REC_WORDS; k++)
			if (slot(i)[k] != ERASED)
				return false;
	return true;
}

#define LINE                                                                                                      \
	"1795502736 fault busfault pc=0001a2b4 lr=0001a2c1 sp=1004e000 cfsr=00008200 hfsr=40000000 far=50000004 " \
	"up=123456 build=c664145b"

static void wait_reset(bool watch, bool normal, unsigned ack)
{
	swdbox_init();
	if (watch)
		BOX->ap_watch = AP_WATCH;
	ap_normal = normal;
	burst_on = true;
	up_int = staged_zero = raised_after_stage = false;
	feeds = 0;
	ack_after = ack;
}

static void fault_wait_tests(void)
{
	/* Watched in the normal mode: out of the burst, the last frame gone
	 * before up_int rises, and done as soon as the AP acks. */
	wait_reset(true, true, 20);
	uint32_t t0 = fake_ms;
	CHECK(swdbox_fault_wait(2000) && up_int && raised_after_stage && BOX->fault_seq == 1 &&
	      feeds == 20 && fake_ms - t0 == 20);

	/* No ack: the watchdog fed for the whole 2 s, then given up. */
	wait_reset(true, true, 0);
	t0 = fake_ms;
	CHECK(!swdbox_fault_wait(2000) && up_int && fake_ms - t0 == 2000 && feeds == 2000);

	/* An ack of an earlier fault is not this one's. */
	wait_reset(true, true, 0);
	BOX->fault_seq = 3;
	BOX->fault_ack = 3;
	CHECK(!swdbox_fault_wait(10) && BOX->fault_seq == 4);

	/* Nor is one left over that matches the next seq. */
	wait_reset(true, true, 0);
	BOX->fault_seq = 3;
	BOX->fault_ack = 4;
	t0 = fake_ms;
	CHECK(!swdbox_fault_wait(10) && BOX->fault_seq == 4 && !BOX->fault_ack &&
	      fake_ms - t0 == 10);

	/* Nobody watching, or the AP off or in wristband mode: no wait and
	 * up_int left alone. */
	wait_reset(false, true, 1);
	CHECK(!swdbox_fault_wait(2000) && !up_int && !feeds && burst_on);
	wait_reset(true, false, 1);
	CHECK(!swdbox_fault_wait(2000) && !up_int && !feeds && burst_on);
	wait_reset(true, true, 1);
	swdbox_ap_gone();
	CHECK(!swdbox_is_ap_watching() && !swdbox_fault_wait(2000) && !up_int && !feeds);

	/* The box as swdtool reads it: the ap fields in its reserved words. */
	swdbox_init();
	CHECK(test_box[0] == MAGIC && test_box[1] == 1 && test_box[8] == IN_SIZE &&
	      offsetof(struct box, ap_watch) == 48 && offsetof(struct box, fault_seq) == 52 &&
	      offsetof(struct box, fault_ack) == 56 && offsetof(struct box, nor) == 60 &&
	      offsetof(struct box, in) == 64);
}

/* A NOR request is answered with the chunk's address, or 0, once, and
 * the main loop stays quick until the AP clears it. */
static void nor_tests(void)
{
	swdbox_init();
	swdbox_poll();
	CHECK(!nor_reads && !swdbox_is_busy());
	BOX->nor = NOR_ASK | 0x1400;
	CHECK(swdbox_is_busy());
	swdbox_poll();
	CHECK(nor_reads == 1 && swdbox_is_busy() && BOX->nor == (uint32_t)(uintptr_t)nor_chunk &&
	      ((uint8_t *)nor_chunk)[3] == 3 && ((uint8_t *)nor_chunk)[0x100] == 0);
	swdbox_poll();
	CHECK(nor_reads == 1);
	BOX->nor = NOR_ASK | 0x400000;
	swdbox_poll();
	CHECK(nor_reads == 2 && BOX->nor == 0 && !swdbox_is_busy());
}

int main(void)
{
	nor_tests();
	/* The words and back, and no record from words that changed. */
	struct fault_rec r = { 1, 2, 3, 4, 5, 6, 7, 8, "twelve chars", "01234567" }, back;
	uint32_t w[REC_WORDS];
	encode(w, &r);
	CHECK(decode(w, &back) && back.wall == 1 && back.up_ms == 2 && back.pc == 3 &&
	      back.lr == 4 && back.sp == 5 && back.cfsr == 6 && back.hfsr == 7 && back.far == 8 &&
	      !strcmp(back.kind, "twelve chars") && !strcmp(back.build, "01234567") &&
	      w[W_DONE] == ERASED);
	w[W_LR] ^= 1;
	CHECK(!decode(w, &back));
	memset(w, 0xff, sizeof w);
	CHECK(!decode(w, &back));

	/* The store filled to its limit leaves the tail of both pages
	 * erased, also from a page that held something else before. */
	memset(fault_test_flash, 0x5a, sizeof fault_test_flash);
	uint8_t val[KV_VALUE_MAX];
	memset(val, 7, sizeof val);
	int full = 0;
	for (int i = 0; i < 12 && !full; i++) {
		char key[8];
		snprintf(key, sizeof key, "key%d", i);
		full = kv_set(key, val, sizeof val);
	}
	CHECK(full == KV_FULL && kv_set("small", val, 300) == 0 &&
	      kv_set("small2", val, 300) == KV_FULL && tails_erased());
	for (int i = 0; i < 7; i++) {
		char key[8];
		snprintf(key, sizeof key, "key%d", i);
		kv_del(key);
	}
	CHECK(kv_set("events", "1 boot\n", 7) == 0 && tails_erased());
	reset();
	CHECK(!fault_has_kept());
	fault_command("", say);
	CHECK(!strcmp(said, "no fault records\n"));

	/* A bus fault: one program call, no erase, the last word left. A
	 * second fault in the same boot changes nothing. */
	cfsr = 0x8200;
	hfsr = 0x40000000;
	bfar = 0x50000004;
	mmfar = 0x11111111;
	programs = erases = 0;
	fault_keep("busfault", 0x1a2b4, 0x1a2c1, 0x1004e000);
	CHECK(programs == 1 && !erases && slot(0)[W_MAGIC] == REC_MAGIC &&
	      slot(0)[W_DONE] == ERASED && slot(1)[0] == ERASED);
	fault_keep("hardfault", 1, 2, 3);
	fault_keep_again();
	CHECK(programs == 1);
	/* What the handler flushes after it erases both pages in turn: the
	 * record is put back before the reset. */
	CHECK(kv_set("a", "1", 1) == 0 && kv_set("b", "2", 1) == 0 && tails_erased());
	fault_keep_again();
	CHECK(slot(0)[W_MAGIC] == REC_MAGIC && decode(slot(0), &back) && back.pc == 0x1a2b4);

	/* The next boot: the line is in the history ahead of the boot's
	 * own, logged, and the record is marked. */
	reset();
	CHECK(fault_has_kept());
	events_poll(0);
	CHECK(strstr(stored_events(),
		     "1 boot\n" LINE "\n1795502736 boot cable 0 usb 0, software POI"));
	CHECK(strstr(logged, "events: " LINE "\n"));
	said[0] = 0;
	fault_command("", say);
	/* The boot's save went to the page of the record or to the other
	 * one: gone from flash, or marked there. The command has it from
	 * the events either way. */
	CHECK(!strcmp(said, "events: " LINE "\n"));
	/* The boot after: nothing more. */
	reset();
	CHECK(!fault_has_kept());
	events_poll(0);
	CHECK(count(stored_events(), " fault ") == 1 && count(stored_events(), " boot ") == 2);

	/* A watchdog record. The boot's save erases the record's page or
	 * the other one, by which slot the store is on: the record is gone
	 * or stays there marked, and is not taken twice either way. */
	cfsr = hfsr = 0;
	fake_rtc = 1795502800u;
	unsigned stayed = 0;
	for (unsigned odd = 0; odd < 2; odd++) {
		CHECK(kv_set("a", "1", 1) == 0 && kv_set("b", "2", 1) == 0 && tails_erased());
		if (odd)
			CHECK(kv_set("a", "2", 1) == 0);
		fault_keep("watchdog", 0x2000, 0x2001, 0x1004e100);
		reset();
		events_poll(0);
		CHECK(count(stored_events(),
			    " fault watchdog pc=00002000 lr=00002001 sp=1004e100 cfsr=00000000 hfsr=00000000 "
			    "far=00000000 ") == 1u + odd);
		said[0] = 0;
		fault_command("", say);
		CHECK(count(said, "events: ") == 2u + odd &&
		      count(said, "fault watchdog") == 1u + odd);
		stayed += marked_slots();
		reset();
		CHECK(!fault_has_kept());
		events_poll(0);
		CHECK(count(stored_events(), " fault watchdog ") == 1u + odd);
	}
	CHECK(stayed == 1);

	/* Store writes before the events are read erase the tails: the
	 * record was read at the start. */
	fault_keep("usagefault", 0x3000, 0x3001, 0x1004e200);
	reset();
	CHECK(kv_set("a", "3", 1) == 0 && kv_set("b", "4", 1) == 0 && tails_erased());
	events_poll(0);
	CHECK(count(stored_events(), " fault usagefault pc=00003000 ") == 1);

	/* A store that does not take the events leaves the record for the
	 * next boot. */
	reset();
	events_poll(0);
	fault_keep("memmanage", 0x4000, 0x4001, 0x1004e300);
	reset();
	write_fails = true;
	events_poll(0);
	CHECK(unsaved && !count(stored_events(), "memmanage"));
	write_fails = false;
	reset();
	CHECK(fault_has_kept());
	events_poll(0);
	CHECK(count(stored_events(), " fault memmanage pc=00004000 ") == 1);
	/* Saved late in the same boot, it is marked then. */
	reset();
	events_poll(0);
	fault_keep("svc", 0x5000, 0x5001, 0x1004e400);
	reset();
	write_fails = true;
	events_poll(0);
	write_fails = false;
	events_flush();
	CHECK(!unsaved && count(stored_events(), " fault svc pc=00005000 ") == 1);
	reset();
	CHECK(!fault_has_kept());

	/* Boots that fault before the events are read: the first sixteen
	 * records are kept, four go into the events a boot, and the store
	 * is never erased for them. */
	events_poll(0);
	CHECK(kv_set("a", "5", 1) == 0 && kv_set("b", "6", 1) == 0 && tails_erased());
	erases = 0;
	for (unsigned i = 0; i < SLOTS + 3; i++) {
		char kind[16];
		snprintf(kind, sizeof kind, "loop%u", i);
		have = false;
		fault_keep(kind, i, i, i);
	}
	CHECK(!erases && decode(slot(SLOTS - 1), &back) && !strcmp(back.kind, "loop15") &&
	      decode(slot(0), &back) && !strcmp(back.kind, "loop0"));
	reset();
	events_poll(0);
	CHECK(count(stored_events(), " fault loop") == 4);

	/* A hard fault, then boots that each note the AP's mode twice: the
	 * history drops the older boots, not the fault, and the command
	 * still shows it whichever page the boots wrote. */
	kv_del(KV_EVENTS);
	reset();
	events_poll(0);
	fake_rtc = 1795503000u;
	fault_keep("hardfault", 0x1e81a, 0x1e819, 0x100489f8);
	for (unsigned i = 0; i < 12; i++) {
		reset();
		events_poll(0);
		events_note("normal mode from the AP, was normal");
		events_note("normal mode from the AP, was normal");
		events_flush();
	}
	said[0] = 0;
	fault_command("", say);
	CHECK(count(stored_events(), " fault hardfault pc=0001e81a lr=0001e819 ") == 1 &&
	      count(said, "events: 1795503000 fault hardfault pc=0001e81a lr=0001e819 ") == 1 &&
	      count(stored_events(), " boot ") > 1);

	fault_wait_tests();

	printf(failures ? "apollo3_fault_test: %d failures\n" : "apollo3_fault_test: ok\n",
	       failures);
	return failures != 0;
}
