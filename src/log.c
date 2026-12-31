/* Persistent log in DRAM that survives a warm reset, laid out as a pstore
 * "ramoops" region (a zone for a record and one for a console ring, each a
 * {signature, start, size} header and data, where the SoC's memory map
 * puts them) so that what reads the region after a reset, a bootloader or
 * a kernel, finds them. The console ring takes every log line; a fault
 * writes one record for the next boot to report. */
#include <string.h>
#include "asteroid.h"
#include "lib/ramoops.h"
#include "log.h"

#define SIG 0x43474244u /* "DBGC" */

struct zone {
	uint32_t sig, start, size;
	uint8_t data[];
};

#define RECORD      ((volatile struct zone *)(uintptr_t)RAMOOPS_RECORD_BASE)
#define CONSOLE     ((volatile struct zone *)(uintptr_t)RAMOOPS_CONSOLE_BASE)
#define CONSOLE_CAP (RAMOOPS_CONSOLE_SIZE - sizeof(struct zone))
#define RECORD_CAP  (RAMOOPS_RECORD_SIZE - sizeof(struct zone))
#define STAGE       ((volatile struct zone *)(uintptr_t)RAMOOPS_STAGE_BASE)

static char previous[RAMOOPS_RECORD_MAX - sizeof(struct zone) + 1];
static bool have_previous, ring_lost, previous_ran;
static const char *previous_stage;
static uint32_t previous_end;
static void (*sink)(const char *s, size_t n);
/* Bytes put in the console ring since boot, counting those it held then:
 * the positions log_read works with, which keep their meaning while the
 * ring wraps. */
static uint32_t written;

static void console_put(char c)
{
	volatile struct zone *z = CONSOLE;
	z->data[z->start] = (uint8_t)c;
	z->start = (z->start + 1) % CONSOLE_CAP;
	if (z->size < CONSOLE_CAP)
		z->size++;
	written++;
}

/* The fault dump repeats the record, so stop before it. */
static uint32_t dump_start(volatile struct zone *z)
{
	static const char mark[] = "\n!!! ";
	uint32_t size = z->size, base = (z->start + CONSOLE_CAP - size) % CONSOLE_CAP;
	uint32_t stop = size > 2048 ? size - 2048 : 0;
	for (uint32_t i = size; have_previous && i-- > stop;) {
		uint32_t k = 0;
		while (k < 5 && i + k < size &&
		       z->data[(base + i + k) % CONSOLE_CAP] == (uint8_t)mark[k])
			k++;
		if (k == 5)
			return i;
	}
	return size;
}

void log_init(void)
{
	volatile struct zone *z = CONSOLE;
	if (z->sig != SIG || z->start >= CONSOLE_CAP || z->size > CONSOLE_CAP) {
		z->sig = SIG;
		z->start = 0;
		z->size = 0;
		ring_lost = true;
	}
	written = z->size;
	volatile struct zone *r = RECORD;
	if (r->sig == SIG && r->size > 0 && r->size <= RECORD_CAP) {
		for (uint32_t i = 0; i < r->size; i++)
			previous[i] = (char)r->data[i];
		previous[r->size] = 0;
		have_previous = true;
	}
	r->sig = 0;
	r->start = 0;
	r->size = 0;
	previous_end = ring_lost ? 0 : dump_start(z);
}

/* Whether the console ring did not survive to this boot: a cold power-on,
 * or another OS ran in between. */
bool log_is_ring_lost(void)
{
	return ring_lost;
}

void log_set_sink(void (*output)(const char *text, size_t len))
{
	sink = output;
}

/* Called from the main loop and from interrupt handlers: the ring
 * indices are updated with interrupts masked so a line from an interrupt
 * cannot tear one the main loop is writing. */
static void log_write(const char *s, size_t n)
{
	uint32_t flags = irq_save();
	for (size_t i = 0; i < n; i++)
		console_put(s[i]);
	if (sink)
		sink(s, n);
	irq_restore(flags);
}

void log_puts(const char *s)
{
	log_write(s, strlen(s));
}

void log_printf(const char *fmt, ...)
{
	char buf[256];
	uint32_t ms = time_ms();
	int n = snprintf(buf, sizeof buf, "[%lu.%03lu] ", ms / 1000, ms % 1000);
	va_list ap;
	va_start(ap, fmt);
	n += vsnprintf(buf + n, sizeof buf - (size_t)n, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof buf - 1)
		n = (int)sizeof buf - 1;
	log_write(buf, (size_t)n);
}

/* A dump record in the kernel's "====<seconds>.<micros>-D\n" header
 * format, which the bootloader's dump command expects. */
void log_record(const char *text)
{
	volatile struct zone *r = RECORD;
	char hdr[32];
	uint32_t us = time_us();
	int n = snprintf(hdr, sizeof hdr, "====%10lu.%06lu-D\n", us / 1000000, us % 1000000);
	uint32_t len = 0;
	for (int i = 0; i < n && len < RECORD_CAP; i++)
		r->data[len++] = (uint8_t)hdr[i];
	for (const char *p = text; *p && len < RECORD_CAP; p++)
		r->data[len++] = (uint8_t)*p;
	r->start = 0;
	r->size = len;
	r->sig = SIG;
	dsb();
}

bool log_has_record(void)
{
	return RECORD->sig == SIG;
}

/* The end of the console ring into the region's console zone, and the
 * fault record, if there is one, into its first dump zone, or after the
 * console where there are none. */
void log_export(volatile uint8_t *region, const struct ramoops_layout *l)
{
	int32_t console = ramoops_console_offset(l);
	if (console < 0)
		return;
	volatile struct zone *z = CONSOLE, *r = RECORD;
	uint32_t size = z->size, base = (z->start + CONSOLE_CAP - size) % CONSOLE_CAP;
	uint32_t an = base + size > CONSOLE_CAP ? CONSOLE_CAP - base : size;
	bool fault = r->sig == SIG && r->size && r->size <= RECORD_CAP;
	struct ramoops_piece p[3] = { { z->data + base, an },
				      { z->data, size - an },
				      { r->data, fault ? r->size : 0 } };
	ramoops_zone_fill(region + console, l->console_size, p, l->record_size ? 2 : 3);
	if (fault && l->record_size)
		ramoops_zone_fill(region, l->record_size, &p[2], 1);
}

uint32_t log_get_end(void)
{
	return written;
}

/* Where the last `lines` lines start. */
uint32_t log_lines_from(unsigned lines)
{
	volatile struct zone *z = CONSOLE;
	uint32_t flags = irq_save();
	uint32_t size = z->size, base = (z->start + CONSOLE_CAP - size) % CONSOLE_CAP,
		 end = written;
	irq_restore(flags);
	uint32_t from = 0;
	unsigned seen = 0;
	if (!lines)
		return end;
	for (uint32_t i = size; i-- > 0;) {
		if (!(i % 4096))
			wdt_feed();
		if (z->data[(base + i) % CONSOLE_CAP] == '\n' && i + 1 < size && ++seen == lines) {
			from = i + 1;
			break;
		}
	}
	return end - size + from;
}

/* Copies up to max bytes from *pos towards end and moves *pos on; what
 * was overwritten since *pos was taken is skipped. */
size_t log_read(uint32_t *pos, uint32_t end, char *buf, size_t max)
{
	volatile struct zone *z = CONSOLE;
	uint32_t flags = irq_save();
	uint32_t size = z->size, start = z->start, w = written;
	if (w - *pos > size)
		*pos = w - size;
	if (end - *pos > w - *pos)
		*pos = end;
	size_t n = 0;
	while (n < max && *pos != end && *pos != w) {
		buf[n++] = (char)z->data[(start + CONSOLE_CAP - (w - *pos)) % CONSOLE_CAP];
		(*pos)++;
	}
	irq_restore(flags);
	return n;
}

void log_grep(const char *pat, unsigned lines, void (*out)(const char *s, size_t n, void *ctx),
	      void *ctx)
{
	volatile struct zone *z = CONSOLE;
	uint32_t size = z->size, base = (z->start + CONSOLE_CAP - size) % CONSOLE_CAP;
	static uint32_t starts[64];
	unsigned found = 0;
	size_t plen = strlen(pat);
	if (lines > 64)
		lines = 64;
	uint32_t end = size;
	uint32_t stop = size > 65536 ? size - 65536 : 0;
	for (uint32_t i = size; i-- > stop && found < lines;) {
		if (i && z->data[(base + i - 1) % CONSOLE_CAP] != '\n')
			continue;
		for (uint32_t j = i; j + plen <= end; j++) {
			size_t k = 0;
			while (k < plen && z->data[(base + j + k) % CONSOLE_CAP] == (uint8_t)pat[k])
				k++;
			if (k == plen) {
				starts[found++] = i;
				break;
			}
		}
		end = i;
	}
	char buf[160];
	while (found--) {
		size_t n = 0;
		for (uint32_t i = starts[found]; i < size && n < sizeof buf; i++) {
			buf[n++] = (char)z->data[(base + i) % CONSOLE_CAP];
			if (buf[n - 1] == '\n')
				break;
		}
		out(buf, n, ctx);
	}
}

/* Where the boot got to before the log is up, four letters in a record of
 * their own; "up  " once it is. The first call keeps what the previous
 * boot left, if it stopped earlier. */
void boot_stage(uint32_t tag)
{
	static bool read;
	static char prev[5];
	volatile struct zone *z = STAGE;
	if (!read) {
		read = true;
		if (z->sig == SIG && z->size == 4) {
			uint32_t t = *(volatile uint32_t *)z->data;
			previous_ran = t == BOOT_STAGE("up  ");
			if (!previous_ran && t != BOOT_STAGE("end "))
				memcpy(prev, &t, 4);
		}
		previous_stage = prev[0] ? prev : NULL;
	}
	z->start = 0;
	z->size = 4;
	*(volatile uint32_t *)z->data = tag;
	z->sig = SIG;
	dsb();
}

const char *boot_get_previous_stage(void)
{
	return previous_stage;
}

/* reboot() leaves the stage "end ". */
bool boot_has_previous_run(void)
{
	return previous_ran;
}

/* 0 without them. */
uint32_t log_get_previous_end(void)
{
	return previous_end;
}

const char *log_get_previous_record(void)
{
	return have_previous ? previous : NULL;
}
