/* The box is the firmware's, at SWD_BOX_BASE: a header with the log
 * region, then an input ring this side fills and an output ring it
 * empties. Each side writes only its own index. */
#include <string.h>
#include "swd_box.h"

#define BOX_VERSION  1u
#define BOX_IN       64u
#define BOX_OUT      (BOX_IN + SWD_BOX_IN_SIZE)
#define BOX_IN_HEAD  16u
#define BOX_OUT_TAIL 28u
#define BOX_ATTACHED 40u
#define NOR_ASK      0x4e000000u

/* The log regions firmwares have had, console then fault record. */
static const struct {
	uint32_t base, console;
} logs[] = {
	{ 0x1005b000u, 0x4000u },
	{ 0x1004f000u, 0x10000u },
};

const char *swd_box_read(const struct swd_link *l, struct swd_box *b)
{
	uint32_t w[12];
	b->magic = 0;
	if (swd_read_block(l, SWD_BOX_BASE, w, 12))
		return "no link to the MCU";
	b->magic = w[0];
	if (w[0] != SWD_BOX_MAGIC)
		return "no firmware console: the stock firmware, or not started";
	b->log_base = b->log_console = 0;
	for (unsigned i = 0; i < sizeof logs / sizeof logs[0]; i++)
		if (w[2] == logs[i].base && w[3] == logs[i].console + 2 * SWD_LOG_RECORD) {
			b->log_base = logs[i].base;
			b->log_console = logs[i].console;
		}
	if (w[1] != BOX_VERSION || !b->log_base || w[8] != SWD_BOX_IN_SIZE ||
	    w[9] != SWD_BOX_OUT_SIZE)
		return "the firmware's console box is of another version";
	if (w[4] >= SWD_BOX_IN_SIZE || w[5] >= SWD_BOX_IN_SIZE || w[6] >= SWD_BOX_OUT_SIZE ||
	    w[7] >= SWD_BOX_OUT_SIZE)
		return "the firmware's console box is corrupt";
	b->in_head = w[4];
	b->in_tail = w[5];
	b->out_head = w[6];
	b->out_tail = w[7];
	return NULL;
}

/* A log zone, {signature, start, size} and the ring after it, read until
 * two reads of its header around the data agree, as the firmware keeps
 * writing. A ring that only moved on while it was read is taken as it
 * was at the first header, less its oldest bytes that the writer may
 * have reached meanwhile: a large ring is never read between two lines
 * of a watch that logs every second. */
static const char *read_zone(const struct swd_link *l, uint32_t addr, uint32_t bytes, bool ring,
			     uint32_t *w, swd_sink sink, void *ctx)
{
	uint32_t cap = bytes - 12;
	for (int tries = 0; tries < 5; tries++) {
		uint32_t a[3], b[3];
		if (swd_read_block(l, addr, a, 3) || swd_read_block(l, addr + 12, w, cap / 4) ||
		    swd_read_block(l, addr, b, 3))
			return "read failed";
		uint32_t skip = 0;
		if (memcmp(a, b, sizeof a)) {
			if (!ring || a[0] != SWD_LOG_SIG || b[0] != SWD_LOG_SIG || a[1] >= cap ||
			    b[1] >= cap || b[2] < a[2])
				continue;
			uint32_t moved = (b[1] + cap - a[1]) % cap;
			skip = a[2] + moved > cap ? a[2] + moved - cap : 0;
		}
		if (a[0] == SWD_LOG_SIG && a[1] < cap && a[2] <= cap && skip < a[2]) {
			const char *d = (const char *)w;
			uint32_t from = ((ring ? a[1] + cap - a[2] : 0) + skip) % cap,
				 n = a[2] - skip, first = cap - from < n ? cap - from : n;
			sink(d + from, first, ctx);
			if (n > first)
				sink(d, n - first, ctx);
		}
		return NULL;
	}
	return "the log kept changing while it was read";
}

const char *swd_box_log(const struct swd_link *l, const struct swd_box *b, bool record,
			uint32_t *buf, swd_sink sink, void *ctx)
{
	if (record)
		return read_zone(l, b->log_base + b->log_console, SWD_LOG_RECORD, false, buf, sink,
				 ctx);
	return read_zone(l, b->log_base, b->log_console, true, buf, sink, ctx);
}

int swd_box_put(const struct swd_link *l, uint8_t c)
{
	struct swd_box b;
	if (swd_box_read(l, &b))
		return SWD_ERR_LINK;
	if ((b.in_head + 1) % SWD_BOX_IN_SIZE == b.in_tail)
		return 1;
	uint32_t at = SWD_BOX_BASE + BOX_IN + b.in_head, w;
	if (swd_read(l, at & ~3u, &w))
		return SWD_ERR_LINK;
	w = (w & ~(0xffu << 8 * (at & 3))) | (uint32_t)c << 8 * (at & 3);
	if (swd_write(l, at & ~3u, w))
		return SWD_ERR_LINK;
	return swd_write(l, SWD_BOX_BASE + BOX_IN_HEAD, (b.in_head + 1) % SWD_BOX_IN_SIZE) ?
		       SWD_ERR_LINK :
		       0;
}

int swd_box_drain(const struct swd_link *l, swd_sink sink, void *ctx)
{
	struct swd_box b;
	if (swd_box_read(l, &b))
		return SWD_ERR_LINK;
	uint32_t tail = b.out_tail, word = 0, w = 0;
	while (tail != b.out_head) {
		uint32_t at = SWD_BOX_BASE + BOX_OUT + tail;
		if ((at & ~3u) != word) {
			word = at & ~3u;
			if (swd_read(l, word, &w))
				return SWD_ERR_LINK;
		}
		char c = (char)(w >> 8 * (at & 3) & 0xff);
		sink(&c, 1, ctx);
		tail = (tail + 1) % SWD_BOX_OUT_SIZE;
	}
	return swd_write(l, SWD_BOX_BASE + BOX_OUT_TAIL, tail) ? SWD_ERR_LINK : 0;
}

int swd_box_nor_ask(const struct swd_link *link, uint32_t off)
{
	if (off % SWD_NOR_CHUNK || off >= SWD_NOR_END)
		return SWD_ERR_REFUSED;
	return swd_write(link, SWD_BOX_BASE + SWD_BOX_NOR, NOR_ASK | off) ? SWD_ERR_LINK : 0;
}

int swd_box_nor_answer(const struct swd_link *link, uint32_t off, uint32_t *addr)
{
	if (swd_read(link, SWD_BOX_BASE + SWD_BOX_NOR, addr))
		return SWD_ERR_LINK;
	if (*addr == (NOR_ASK | off))
		return 1;
	if (*addr % 4 || *addr < SWD_SRAM_BASE || *addr > SWD_SRAM_END - SWD_NOR_CHUNK)
		return SWD_ERR_REFUSED;
	return 0;
}

int swd_box_nor_stop(const struct swd_link *link)
{
	return swd_write(link, SWD_BOX_BASE + SWD_BOX_NOR, 0);
}

int swd_box_attach(const struct swd_link *l, bool on)
{
	return swd_write(l, SWD_BOX_BASE + BOX_ATTACHED, on);
}
