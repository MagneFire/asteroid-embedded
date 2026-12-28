/* notify_feed on the XML chunks the phone writes; the first byte picks where the input is split. */
#include <stddef.h>
#include <stdint.h>
#include "asteroid.h"
#include "notify/notify.h"

uint32_t rtc_read(void)
{
	return 1000;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	if (!size)
		return 0;
	size_t cut = 1 + data[0] % (size > 1 ? size - 1 : 1);
	if (cut > size)
		cut = size;
	notify_feed(data + 1, (unsigned)(cut - 1));
	notify_feed(data + cut, (unsigned)(size - cut));
	for (unsigned i = 0; i < notify_get_count(); i++)
		(void)notify_get(i);
	notify_snooze(1, 5000);
	notify_tick(10000);
	notify_dismiss_all();
	return 0;
}
