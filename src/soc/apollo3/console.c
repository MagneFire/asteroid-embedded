#include "asteroid.h"
#include "companion/companion.h"
#include "console/console.h"

static void cmd_link(const char *args)
{
	if (!*args)
		companion_status(console_say);
	else if (!companion_set_mode(args))
		console_say("usage: link [normal | wristband]\n");
}

static void cmd_burst(const char *args)
{
	burst_command(args, console_say);
}

static void cmd_cache(const char *args)
{
	cache_command(args, console_say);
}

static void cmd_fault(const char *args)
{
	fault_command(console_skip_spaces(args), console_say);
}

static const struct console_command mcu_side_commands[] = {
	{ "link", "[normal | wristband]", cmd_link },
	{ "burst", "[on|off]", cmd_burst },
	{ "cache", "[wait 1-3]", cmd_cache },
	{ "fault", "[test | hang]", cmd_fault },
	{ 0 },
};

const struct console_command *const soc_commands[] = { mcu_side_commands, NULL };
