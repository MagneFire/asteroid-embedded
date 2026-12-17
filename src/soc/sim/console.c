#include "asteroid.h"
#include "console/console.h"

static void cmd_sim(const char *args)
{
	sim_command(args, console_say);
}

static const struct console_command sim_commands[] = {
	{ "sim", SIM_USAGE, cmd_sim },
	{ 0 },
};

const struct console_command *const soc_commands[] = { sim_commands, NULL };
