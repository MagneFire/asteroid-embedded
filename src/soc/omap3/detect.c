/* Which watch this is, and why it started. There is one OMAP3 watch, so
 * the bootloader's tree only has to confirm it; what the bootloader
 * adds to the tree's chosen node says how the watch came up. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "lib/fdt.h"
#include "log.h"

const struct board *board = &board_minnow;
const char *board_detected_by = "nothing, assumed";
bool board_assumed;

static char reason[48] = "no boot reason";

const char *boot_get_reason(void)
{
	return reason;
}

const char *boot_get_args(void)
{
	return NULL;
}

/* The bootloader names the panel it found and the version of the
 * settings it gave it, which are the ones the display driver has. */
#define PANEL_SETTINGS 0x081214u
static bool panel_lit;

bool boot_is_panel_lit(void)
{
	return panel_lit;
}

void board_detect(uint32_t machtype, const void *fdt)
{
	const char *model = NULL;
	if (fdt_is_valid(fdt)) {
		uint32_t len;
		const char *compat = fdt_prop(fdt, "/", "compatible", &len);
		model = fdt_prop(fdt, "/", "model", NULL);
		if (compat && fdt_strlist_has(compat, len, board_minnow.compatible))
			board_detected_by = "device tree";
		else
			board_assumed = true;
		const char *args = fdt_prop(fdt, "/chosen", "bootargs", &len);
		const uint8_t *powerup = fdt_prop(fdt, "/chosen", "mmi,powerup_reason", NULL);
		char why[20], hwrev[8], panel[24];
		if (args) {
			if (fdt_get_bootarg(args, len, "panel_minnow.panel_param=", panel,
					    sizeof panel)) {
				uint32_t version = 0;
				const char *v = strchr(panel, '#');
				for (v = v ? v + 1 : ""; *v >= '0' && *v <= '9'; v++)
					version = version * 10 + (uint32_t)(*v - '0');
				panel_lit = panel[0] >= '2' && panel[0] <= '9' && panel[1] == '#' &&
					    version == PANEL_SETTINGS;
			}
			fdt_get_bootarg(args, len, "androidboot.bootreason=", why, sizeof why);
			fdt_get_bootarg(args, len, "androidboot.hwrev=", hwrev, sizeof hwrev);
			snprintf(reason, sizeof reason, "%s, power-up %02x%02x%02x%02x, hwrev %s",
				 why[0] ? why : "?", powerup ? powerup[0] : 0,
				 powerup ? powerup[1] : 0, powerup ? powerup[2] : 0,
				 powerup ? powerup[3] : 0, hwrev[0] ? hwrev : "?");
		}
	} else
		board_assumed = true;
	log_printf("board: %s by %s (tree %08lx %s, machtype %lu)\n", board->name,
		   board_detected_by, (uint32_t)(uintptr_t)fdt, model ? model : "none", machtype);
}
