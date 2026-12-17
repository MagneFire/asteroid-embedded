/* The weather characteristics: the first two bytes pick which one is written. */
#include <stddef.h>
#include <stdint.h>
#include "asteroid.h"
#include "storage/storage.h"
#include "weather/weather.h"

uint32_t rtc_read(void)
{
	return 1000;
}

int kv_get(const char *key, void *buf, uint32_t cap)
{
	return -1;
}

int kv_set(const char *key, const void *buf, uint32_t len)
{
	return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	if (size < 2)
		return 0;
	weather_write((uint16_t)(0x8001 + (data[0] & 3)), data + 2,
		      (unsigned)(size - 2 > data[1] ? data[1] : size - 2));
	weather_write((uint16_t)(0x8001 + ((data[0] >> 2) & 3)), data + 2, (unsigned)(size - 2));
	(void)weather_get();
	return 0;
}
