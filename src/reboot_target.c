#include <string.h>
#include "asteroid.h"

enum reboot_target reboot_target;

void reboot_set_target(const char *name)
{
	reboot_target = !strcmp(name, "bootloader") ? REBOOT_BOOTLOADER :
			!strcmp(name, "recovery")   ? REBOOT_RECOVERY :
						      REBOOT_SYSTEM;
}
