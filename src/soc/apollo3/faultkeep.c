/* A fault's record in flash. No SRAM comes through the boot loader, so
 * the record in the log region is gone at the next boot. The last 512
 * bytes of each of the store's two pages are kept free of key/value
 * records and stay erased after a slot is written: a record of 16 words
 * goes into the first of their slots that is still erased, by one call
 * of the ROM's program helper. That erases no page and reads no state
 * in RAM that a fault could have damaged. The next boot puts the
 * records into the event history and then clears their last word, as a
 * page keeps its tail until the store writes that page again. */
#include <string.h>
#include "asteroid.h"
#include "lib/crc32.h"
#include "storage/storage.h"
#include "events.h"

#define REC_MAGIC      0x31544c46u /* "FLT1" */
#define REC_WORDS      16u
#define TAIL_SLOTS     (KV_SLOT_TAIL / (REC_WORDS * 4))
#define SLOTS          (2 * TAIL_SLOTS)
#define ERASED         0xffffffffu
#define CFSR_MMARVALID BIT(7)
#define CFSR_BFARVALID BIT(15)

enum {
	W_MAGIC,
	W_WALL,
	W_UP,
	W_PC,
	W_LR,
	W_SP,
	W_CFSR,
	W_HFSR,
	W_FAR,
	W_KIND,
	W_BUILD = W_KIND + 3,
	W_CRC = W_BUILD + 2,
	W_DONE
};

_Static_assert(W_DONE == REC_WORDS - 1 && TAIL_SLOTS >= 1 && KV_SLOT_TAIL % (REC_WORDS * 4) == 0,
	       "record slots");

struct fault_rec {
	uint32_t wall, up_ms, pc, lr, sp, cfsr, hfsr, far;
	char kind[13], build[9];
};

#ifdef HOST_TEST
extern uint32_t fault_test_flash[STORE_FLASH_SIZE / 4];
#define FLASH_WORDS fault_test_flash
#else
#define FLASH_WORDS ((const uint32_t *)(uintptr_t)STORE_FLASH_BASE)
#endif

static uint32_t slot_addr(unsigned i)
{
	return STORE_FLASH_BASE + (i / TAIL_SLOTS + 1) * FLASH_PAGE - KV_SLOT_TAIL +
	       i % TAIL_SLOTS * REC_WORDS * 4;
}

static const uint32_t *slot(unsigned i)
{
	return FLASH_WORDS + (slot_addr(i) - STORE_FLASH_BASE) / 4;
}

static void encode(uint32_t w[REC_WORDS], const struct fault_rec *r)
{
	memset(w, 0, REC_WORDS * 4);
	w[W_MAGIC] = REC_MAGIC;
	w[W_WALL] = r->wall;
	w[W_UP] = r->up_ms;
	w[W_PC] = r->pc;
	w[W_LR] = r->lr;
	w[W_SP] = r->sp;
	w[W_CFSR] = r->cfsr;
	w[W_HFSR] = r->hfsr;
	w[W_FAR] = r->far;
	memcpy(&w[W_KIND], r->kind, strnlen(r->kind, 12));
	memcpy(&w[W_BUILD], r->build, strnlen(r->build, 8));
	w[W_CRC] = crc32(0, w, W_CRC * 4);
	w[W_DONE] = ERASED;
}

static bool decode(const uint32_t *w, struct fault_rec *r)
{
	if (w[W_MAGIC] != REC_MAGIC || w[W_CRC] != crc32(0, w, W_CRC * 4))
		return false;
	*r = (struct fault_rec){ w[W_WALL], w[W_UP],   w[W_PC],  w[W_LR], w[W_SP],
				 w[W_CFSR], w[W_HFSR], w[W_FAR], "",      "" };
	memcpy(r->kind, &w[W_KIND], 12);
	memcpy(r->build, &w[W_BUILD], 8);
	return true;
}

static void line(char *buf, size_t n, const struct fault_rec *r)
{
	snprintf(
		buf, n,
		"%lu fault %s pc=%08lx lr=%08lx sp=%08lx cfsr=%08lx hfsr=%08lx far=%08lx up=%lu build=%s",
		r->wall, r->kind, r->pc, r->lr, r->sp, r->cfsr, r->hfsr, r->far, r->up_ms,
		r->build);
}

/* One word more than a record: the ROM reads past the source's last
 * word. */
static uint32_t rec[REC_WORDS + 1];
static bool have;

/* The last word is left erased for the boot that reads the record. */
static void put(void)
{
	for (unsigned i = 0; i < SLOTS; i++) {
		const uint32_t *w = slot(i);
		unsigned k = 0;
		while (k < REC_WORDS && w[k] == ERASED)
			k++;
		if (k == REC_WORDS) {
			flash_program(slot_addr(i), rec, W_DONE);
			return;
		}
	}
}

/* From a fault or watchdog handler. Only the first fault of a boot is
 * kept: one in the handler itself says less. */
void fault_keep(const char *kind, uint32_t pc, uint32_t lr, uint32_t sp)
{
	if (have)
		return;
	have = true;
	struct fault_rec r = { rtc_read(),      time_ms(),       pc, lr, sp,
			       readl(SCB_CFSR), readl(SCB_HFSR), 0,  "", "" };
	r.far = r.cfsr & CFSR_BFARVALID ? readl(SCB_BFAR) :
		r.cfsr & CFSR_MMARVALID ? readl(SCB_MMFAR) :
					  0;
	memcpy(r.kind, kind, strnlen(kind, 12));
	memcpy(r.build, build_id, strnlen(build_id, 8));
	encode(rec, &r);
	put();
}

/* Right before the reset: what the handler flushed to the store after
 * fault_keep may have erased the record's page. */
void fault_keep_again(void)
{
	if (!have)
		return;
	for (unsigned i = 0; i < SLOTS; i++)
		if (!memcmp(slot(i), rec, W_DONE * 4))
			return;
	put();
}

static struct {
	struct fault_rec rec;
	uint8_t slot;
} kept[4];

static unsigned nkept, taken, marked;

/* At the start, before the store is written: a write erases the tail
 * of its page. */
void fault_kept_load(void)
{
	nkept = taken = marked = 0;
	for (unsigned i = 0; i < SLOTS && nkept < ARRAY_SIZE(kept); i++)
		if (slot(i)[W_DONE] == ERASED && decode(slot(i), &kept[nkept].rec))
			kept[nkept++].slot = (uint8_t)i;
}

/* Whether a boot before this one left a record not yet in the events. */
bool fault_has_kept(void)
{
	return nkept != 0;
}

/* The next record as a line for the event history. */
bool fault_kept_line(char *buf, size_t n)
{
	if (taken >= nkept)
		return false;
	line(buf, n, &kept[taken++].rec);
	return true;
}

/* The lines taken are in the store now. */
void fault_kept_done(void)
{
	static const uint32_t zero[2];
	for (; marked < taken; marked++) {
		const uint32_t *w = slot(kept[marked].slot);
		if (w[W_MAGIC] == REC_MAGIC && w[W_DONE] == ERASED)
			flash_program(slot_addr(kept[marked].slot) + W_DONE * 4, zero, 1);
	}
}

/* fault [test | hang]: the faults kept, a fault by an undefined
 * instruction, or a loop for the watchdog to end. A record is in flash
 * until the boot after it has it in the events; that boot's own write
 * of the store may already erase it. */
void fault_command(const char *args, void (*say)(const char *fmt, ...))
{
	if (!strcmp(args, "test"))
		__builtin_trap();
	if (!strcmp(args, "hang"))
		for (;;)
			;
	if (*args) {
		say("usage: fault [test | hang]\n");
		return;
	}
	unsigned n = 0;
	for (unsigned i = 0; i < SLOTS; i++) {
		struct fault_rec r;
		char text[200];
		if (slot(i)[W_DONE] != ERASED || !decode(slot(i), &r))
			continue;
		line(text, sizeof text, &r);
		say("%u: %s, not in the events yet\n", i, text);
		n++;
	}
	for (const char *line = events_get_text(); *line;) {
		const char *newline = strchr(line, '\n');
		int len = newline ? (int)(newline - line) : (int)strlen(line);
		if (events_is_fault(line)) {
			say("events: %.*s\n", len, line);
			n++;
		}
		line += len + (newline != NULL);
	}
	if (!n)
		say("no fault records\n");
}
