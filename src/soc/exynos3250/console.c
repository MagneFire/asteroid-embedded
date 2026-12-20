#include "asteroid.h"
#include "console/console.h"

static void cmd_cpu(const char *args)
{
	cpu_clock_command(args, console_say);
}

static void cmd_unused(const char *args)
{
	unused_command(args, console_say);
}

static void cmd_hang(const char *args)
{
	watchdog_test();
}

static const struct console_command exynos_commands[] = {
	{ "cpu", "[auto | fast | <MHz>]", cmd_cpu },
	{ "unused", "[on|off]", cmd_unused },
	{ "hang", "", cmd_hang },
	{ 0 },
};

const struct console_command *const soc_commands[] = { exynos_commands, NULL };
