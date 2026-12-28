/* Which watch this is, and why it started. There is one BCM23550 watch,
 * so u-boot's tree only has to confirm it; what u-boot adds to the
 * tree's bootargs says how the watch came up and whether the panel
 * shows its picture. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "lib/fdt.h"
#include "log.h"

#define ROOT_RSTSTS (ROOT_RST_BASE + 0x18)
#define COMPATIBLE  "bcm,java"
#define PANEL       "NT35310_Brooks"

const struct board *board = &board_tetra;
const char *board_detected_by = "nothing, assumed";
bool board_assumed;

static char reason[72] = "no boot reason";
static char args_line[120];
static bool panel_lit;

const char *boot_get_reason(void)
{
	return reason;
}

const char *boot_get_args(void)
{
	return args_line[0] ? args_line : NULL;
}

bool bcm_boot_is_panel_lit(void)
{
	return panel_lit;
}

static const struct {
	const char *key, *label;
} logged_args[] = {
	{ "bootreason=", "reason" },     { "startup=", "startup" }, { "warmboot=", "warmboot" },
	{ "androidboot.mode=", "mode" }, { "lcd_panel=", "panel" },
};

static void read_bootargs(const char *args, uint32_t len)
{
	char v[24], why[20], startup[12], warm[12];
	unsigned n = 0;
	for (unsigned i = 0; i < ARRAY_SIZE(logged_args) && n < sizeof args_line; i++)
		if (fdt_get_bootarg(args, len, logged_args[i].key, v, sizeof v))
			n += (unsigned)snprintf(args_line + n, sizeof args_line - n, " %s=%s",
						logged_args[i].label, v);
	if (!n)
		snprintf(args_line, sizeof args_line, " none known");
	fdt_get_bootarg(args, len, "lcd_panel=", v, sizeof v);
	panel_lit = !strcmp(v, PANEL);
	fdt_get_bootarg(args, len, "bootreason=", why, sizeof why);
	fdt_get_bootarg(args, len, "startup=", startup, sizeof startup);
	fdt_get_bootarg(args, len, "warmboot=", warm, sizeof warm);
	snprintf(reason, sizeof reason, "%s, startup %s, warmboot %s", why[0] ? why : "?",
		 startup[0] ? startup : "?", warm[0] ? warm : "?");
}

void board_detect(uint32_t machtype, const void *fdt)
{
	const char *model = NULL;
	if (fdt_is_valid(fdt)) {
		uint32_t len;
		const char *compat = fdt_prop(fdt, "/", "compatible", &len);
		model = fdt_prop(fdt, "/", "model", NULL);
		if (compat && fdt_strlist_has(compat, len, COMPATIBLE))
			board_detected_by = "device tree";
		else
			board_assumed = true;
		const char *args = fdt_prop(fdt, "/chosen", "bootargs", &len);
		if (args)
			read_bootargs(args, len);
	} else
		board_assumed = true;
	size_t n = strlen(reason);
	snprintf(reason + n, sizeof reason - n, ", reset status %08lx", readl(ROOT_RSTSTS));
	log_printf("board: %s by %s (tree %08lx %s, machtype %lu)\n", board->name,
		   board_detected_by, (uint32_t)(uintptr_t)fdt, model ? model : "none", machtype);
	if (args_line[0])
		log_printf("bootargs:%s\n", args_line);
}
