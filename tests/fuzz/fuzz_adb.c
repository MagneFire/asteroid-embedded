/* adb messages from the host, fed in the sizes the USB port would hand over; the console is a stub. */
#include <stdbool.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "asteroid.h"
#include "usb/adb.h"
#include "console/console.h"

static uint32_t now;
static jmp_buf rebooted;

void reboot(void)
{
	longjmp(rebooted, 1);
}

uint32_t time_ms(void)
{
	return now += 100;
}

void console_input(const char *buf, size_t n)
{
}

bool console_exec(const char *line, void (*out)(const char *s, size_t n, void *ctx),
		  size_t (*room)(void *ctx), void *ctx, void (*done)(void *ctx))
{
	return false;
}

void console_cancel(void *ctx)
{
}

void console_attach(void (*out)(const char *s, size_t n, void *ctx), size_t (*room)(void *ctx),
		    void *ctx, bool tty)
{
}

void console_detach(void (*out)(const char *text, size_t len, void *ctx), void *ctx)
{
}

bool console_is_busy(void)
{
	return false;
}

static bool send(const void *buf, uint32_t len)
{
	return true;
}

static const struct adb_transport transport = { .send = send };

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	adb_init(&transport, "ro.product.name=fuzz");
	if (setjmp(rebooted))
		return 0;
	size_t at = 0;
	while (at < size) {
		uint32_t want = adb_get_rx_expected();
		size_t n = size - at;
		if (n > want)
			n = want;
		if (data[at] & 0x80 && at + 1 < size)
			adb_rx_xfer(data + at, want, n, data[at] & 1);
		else
			adb_rx(data + at, (uint32_t)n);
		at += n;
		adb_poll();
	}
	adb_rx_resync();
	adb_poll();
	return 0;
}
