#include "asteroid.h"
#include "console/console.h"
#include "sensors/mcu_swd.h"

static void cmd_mcu(const char *args)
{
	mcu_command(args, console_say);
}

static const struct console_command mcu_commands[] = {
	{ "mcu", MCU_USAGE, cmd_mcu },
	{ 0 },
};

const struct console_command *const soc_commands[] = { mcu_commands, NULL };
