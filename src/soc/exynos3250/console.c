#include "asteroid.h"
#include "console/console.h"

static void cmd_hang(const char *args)
{
	watchdog_test();
}

static const struct console_command exynos_commands[] = {
	{ "hang", "", cmd_hang },
	{ 0 },
};

const struct console_command *const soc_commands[] = { exynos_commands, NULL };
