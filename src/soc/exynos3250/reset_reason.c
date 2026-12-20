#include "asteroid.h"

static const struct {
	uint32_t mask;
	const char *name;
} causes[] = {
	{ BIT(29), "software" },          { BIT(28), "warm" },     { BIT(26), "ISP watchdog" },
	{ BIT(25), "FSYS watchdog" },     { BIT(20), "watchdog" }, { BIT(16), "pin" },
	{ BIT(1) | BIT(0), "core warm" },
};

void reset_reason_format(char *buf, size_t n, uint32_t rst_stat)
{
	size_t len = 0;
	for (unsigned i = 0; i < ARRAY_SIZE(causes) && len < n; i++)
		if (rst_stat & causes[i].mask)
			len += (size_t)snprintf(buf + len, n - len, "%s%s", len ? ", " : "",
						causes[i].name);
	if (len < n)
		snprintf(buf + len, n - len, "%sreset (status %08lx)", len ? " " : "other ",
			 rst_stat);
}
