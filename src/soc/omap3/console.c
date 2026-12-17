#include "console/console.h"

extern const struct console_command sgx_commands[];

const struct console_command *const soc_commands[] = { sgx_commands, NULL };
