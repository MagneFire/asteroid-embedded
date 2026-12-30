/* What the shared drivers ask for that the BG does not have: its sensors
 * are always powered, and there is no file system. */
#include "asteroid.h"
#include "board/board.h"
#include "sensors/fmath.h"
#include "storage/firmware.h"

float sqrtf(float value);

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	return 0;
}

void wake_pin_set(unsigned pin, enum wake_pin_level level)
{
}

/* NOLINTNEXTLINE(bugprone-easily-swappable-parameters) */
int firmware_read_from(const char *part, const char *path, uint32_t off, void *buf, uint32_t len)
{
	return -ENODEV;
}

/* fm_sqrt without an FPU: an estimate from the exponent, then Newton. */
float sqrtf(float value)
{
	union {
		float number;
		uint32_t bits;
	} root = { .number = value };

	if (!(value > 0))
		return 0;
	root.bits = (root.bits >> 1) + 0x1fbd1df5u;
	for (int i = 0; i < 3; i++)
		root.number = (root.number + value / root.number) * 0.5f;
	return root.number;
}
