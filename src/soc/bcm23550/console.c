#include "asteroid.h"
#include "console/console.h"

static void cmd_usb(const char *args)
{
	bcmpmu_otg_command(args, console_say);
}

static void cmd_modem(const char *args)
{
	modem_command(args, console_say);
}

static const struct console_command bcm_commands[] = {
	{ "usb", "otg [auto|on]", cmd_usb },
	{ "modem", "[park | cp norf | cplog on|off | crash [addr] | status]", cmd_modem },
	{ 0 },
};

const struct console_command *const soc_commands[] = { bcm_commands, NULL };
