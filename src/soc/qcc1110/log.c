/* What this firmware says, kept until main can send it to the AP. */
#include "asteroid.h"
#include "bg.h"

#define LINE_MAX 160

static char ring[1024];
static uint32_t head, tail;

void log_puts(const char *text)
{
	for (; *text; text++) {
		ring[head++ % sizeof ring] = *text;
		if (head - tail > sizeof ring)
			tail++;
	}
}

void log_printf(const char *fmt, ...)
{
	char line[LINE_MAX];
	va_list args;
	va_start(args, fmt);
	vsnprintf(line, sizeof line, fmt, args);
	va_end(args);
	log_puts(line);
}

unsigned log_peek(char *text, unsigned size)
{
	unsigned count = head - tail < size ? head - tail : size;
	for (unsigned i = 0; i < count; i++)
		text[i] = ring[(tail + i) % sizeof ring];
	return count;
}

void log_drop(unsigned count)
{
	tail += count;
}
