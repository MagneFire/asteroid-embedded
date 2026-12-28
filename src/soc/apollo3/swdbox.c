/* The console over SWD: the application processor reads and writes this
 * SRAM block through the debug port while the core runs. It finds the
 * block by its magic at SWD_BOX_BASE, with the address and size of the
 * log region in it. Input is a ring the other side fills and this side
 * empties; output is the reverse. Each side writes only its own index,
 * after the data, so neither needs a lock. Output that finds the ring
 * full is dropped: nobody may be reading.
 *
 * The AP sets ap_watch while it runs and can read us over SWD. A fault
 * then raises up_int with the link's last frame gone, so the AP takes
 * the read for a bad one and comes to look, and waits for it to copy
 * fault_seq into fault_ack before the reset.
 *
 * The AP reads the external NOR flash a chunk at a time through nor: it
 * asks with NOR_ASK and the offset, and gets back the chunk's address
 * once it has been read into SRAM, or 0. It clears nor when done.
 * Nothing here writes the NOR. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "console/console.h"
#include "companion/companion.h"
#include "companion/wire.h"

#define MAGIC     0x58425753u /* "SWBX" */
#define VERSION   1u
#define IN_SIZE   256u
#define OUT_SIZE  (SWD_BOX_SIZE - IN_SIZE - 64u)
#define AP_WATCH  0x54575041u /* "APWT" */
#define NOR_ASK   0x4e000000u
#define NOR_TAG   0xff000000u
#define NOR_CHUNK 1024u
#ifndef BOX_ADDR
#define BOX_ADDR SWD_BOX_BASE
#endif

struct box {
	uint32_t magic, version, log_base, log_size;
	uint32_t in_head, in_tail;   /* head written over SWD */
	uint32_t out_head, out_tail; /* tail written over SWD */
	uint32_t in_size, out_size, attached, dropped;
	uint32_t ap_watch, fault_seq, fault_ack; /* ap_watch and fault_ack over SWD */
	uint32_t nor;                            /* asked over SWD, answered here */
	uint8_t in[IN_SIZE];
	uint8_t out[OUT_SIZE];
};

_Static_assert(sizeof(struct box) <= SWD_BOX_SIZE, "SWD box too big");

#define BOX ((volatile struct box *)(uintptr_t)BOX_ADDR)

static uint32_t nor_chunk[NOR_CHUNK / 4];

static size_t out_room(void *ctx)
{
	volatile struct box *b = BOX;
	return OUT_SIZE - 1 - (b->out_head + OUT_SIZE - b->out_tail) % OUT_SIZE;
}

static void out(const char *s, size_t n, void *ctx)
{
	volatile struct box *b = BOX;
	uint32_t head = b->out_head;
	for (size_t i = 0; i < n; i++) {
		if (out_room(ctx) == 0) {
			b->dropped += (uint32_t)(n - i);
			break;
		}
		b->out[head] = (uint8_t)s[i];
		head = (head + 1) % OUT_SIZE;
		barrier();
		b->out_head = head;
	}
}

void swdbox_init(void)
{
	volatile struct box *b = BOX;
	memset((void *)(uintptr_t)BOX_ADDR, 0, sizeof(struct box));
	b->version = VERSION;
	b->log_base = RAMOOPS_BASE;
	b->log_size = RAMOOPS_SIZE;
	b->in_size = IN_SIZE;
	b->out_size = OUT_SIZE;
	barrier();
	b->magic = MAGIC;
}

/* The other side sets attached while it has a terminal open. */
void swdbox_poll(void)
{
	static bool attached;
	volatile struct box *b = BOX;
	if (b->magic != MAGIC)
		return;
	bool now = b->attached != 0;
	if (now != attached) {
		attached = now;
		if (now)
			console_attach(out, out_room, NULL, true);
		else
			console_detach(out, NULL);
	}
	uint32_t head = b->in_head % IN_SIZE, tail = b->in_tail % IN_SIZE;
	barrier();
	while (tail != head) {
		char buf[32];
		size_t n = 0;
		while (tail != head && n < sizeof buf) {
			buf[n++] = (char)b->in[tail];
			tail = (tail + 1) % IN_SIZE;
		}
		barrier();
		b->in_tail = tail;
		console_input(buf, n);
	}
	uint32_t ask = b->nor;
	if ((ask & NOR_TAG) == NOR_ASK)
		b->nor = nor_read(ask & ~NOR_TAG, nor_chunk, NOR_CHUNK) ?
				 0 :
				 (uint32_t)(uintptr_t)nor_chunk;
}

bool swdbox_is_busy(void)
{
	return BOX->nor != 0;
}

bool swdbox_is_ap_watching(void)
{
	volatile struct box *b = BOX;
	return b->magic == MAGIC && b->ap_watch == AP_WATCH;
}

void swdbox_ap_gone(void)
{
	BOX->ap_watch = 0;
}

/* From a fault handler: no interrupts, so SWD cannot end a burst. */
bool swdbox_fault_wait(uint32_t ms)
{
	static const uint8_t none[WIRE_HEADER];
	volatile struct box *b = BOX;
	if (!swdbox_is_ap_watching() || !companion_is_ap_normal())
		return false;
	burst_leave();
	ios_stage(none, sizeof none, NULL, 0);
	uint32_t seq = b->fault_seq + 1;
	b->fault_ack = 0;
	barrier();
	b->fault_seq = seq;
	barrier();
	gpio_set(board->ap_link.up_int, 1);
	for (uint32_t t0 = time_ms(); time_ms() - t0 < ms;) {
		wdt_feed();
		if (b->fault_ack == seq)
			return true;
	}
	return false;
}
