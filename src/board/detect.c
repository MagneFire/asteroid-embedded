/* Which watch this is. The QCDT table in the boot image holds one
 * device tree per watch and each watch's bootloader passes the one whose
 * board-id it has, so the tree's compatible names the watch; SMEM's
 * board-id cannot (sturgeon and sparrow both read platform 8, subtype 4).
 * If the tree is missing, the size of the bootloader's splash, which is
 * the panel's, tells them apart.
 *
 * smelt's SMEM platform, the one its trees ask for, and its panel size go
 * first: its bootloader's way of choosing a tree is not known, and one
 * that falls back to another watch's tree must not get smelt the other
 * watch's charger setup. Without a splash, a tree is not proof either, and
 * smelt's fuel gauge is asked: this only happens with the display off, so
 * the other watches' boots stay as they are. With neither a tree nor a
 * splash the first table is a guess, and board_assumed keeps its charger
 * setup from running.
 *
 * On the APQ8009W only the tree names catfish, swift, narwhal or beluga:
 * swift reads subtype 5 like catfish, and both have a 400x400 panel.
 * Without one the watch gets catfish's display and USB and none of its
 * other parts, whose pins could be another watch's touch reset or charger
 * bus. beluga's two sizes share a tree, as its bootloader picks one by
 * hardware revision and another bootloader by board-id alone: the panel
 * the bootloader lit tells them apart, or else the one lk2nd writes into
 * the tree or the vendor bootloader names.
 *
 * On the SDA429W only the tree names hoki. Without one the watch gets none
 * of its pins or buses, not even a panel. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "display/display.h"
#include "lib/fdt.h"
#include "soc/max17050.h"

static const struct board *const boards[] = { &board_sturgeon, &board_sparrow, &board_smelt,
					      &board_dory, &board_lenok };
static const struct board *const boards_8009[] = { &board_catfish, &board_swift, &board_narwhal,
						   &board_sawfish, &board_ray,   &board_firefish,
						   &board_beluga };
static const struct board *const boards_429[] = { &board_hoki };
static const struct board *const shared_8009[] = { &board_catfish, &board_sawfish, &board_ray,
						   &board_firefish };

const struct board *board;
const char *board_detected_by;
bool board_assumed;

static const struct board *by_compatible(const void *fdt, const struct board *const *list,
					 unsigned n)
{
	uint32_t len;
	const char *compat = fdt_prop(fdt, "/", "compatible", &len);
	for (unsigned i = 0; compat && i < n; i++)
		if (fdt_strlist_has(compat, len, list[i]->compatible))
			return list[i];
	return NULL;
}

/* Only a subtype that one watch alone has. */
static const struct board *by_subtype(uint32_t subtype)
{
	const struct board *found = NULL;
	for (unsigned i = 0; subtype && i < ARRAY_SIZE(boards_8009); i++)
		if (subtype == boards_8009[i]->smem_subtype) {
			if (found)
				return NULL;
			found = boards_8009[i];
		}
	return found;
}

static struct board unknown_8009;

static const struct board *bare_8009(void)
{
	unknown_8009 = (struct board){
		.name = "apq8009w",
		.panel = board_catfish.panel,
		.firmware_dirs = board_catfish.firmware_dirs,
		.firmware_part = board_catfish.firmware_part,
		.pmic_mpm = board_catfish.pmic_mpm,
	};
	memcpy(unknown_8009.usb_phy_init, board_catfish.usb_phy_init,
	       sizeof unknown_8009.usb_phy_init);
	return &unknown_8009;
}

static const struct board *bare_429(void)
{
	static struct board unknown_429;
	unknown_429 = (struct board){
		.name = "sda429w",
		.hole_end = HOLE_429_END,
	};
	return &unknown_429;
}

/* Neither size confirmed: the 41 mm cell's charging is safe for both. */
static struct board beluga_unsure;

static const struct board *beluga_size(const void *fdt, uint32_t *w, uint32_t *h)
{
	const struct board *small = &board_beluga_41, *big = &board_beluga;
	display_splash_size(w, h);
	if (*w == small->panel.width && *h == small->panel.height)
		return small;
	if (*w == big->panel.width && *h == big->panel.height)
		return big;
	uint32_t len;
	const char *panel = fdt_prop(fdt, "/panel", "compatible", &len);
	if (panel && fdt_strlist_has(panel, len, "oppo,beluga-everdisplay-320x360"))
		return small;
	if (panel && fdt_strlist_has(panel, len, "oppo,beluga-visionox-402x476"))
		return big;
	const char *args = fdt_prop(fdt, "/chosen", "bootargs", &len);
	char v[72];
	if (args && fdt_get_bootarg(args, len, "mdss_mdp3.panel=", v, sizeof v))
		for (const char *p = v; *p; p++)
			if (!strncmp(p, "320x360", 7))
				return small;
	beluga_unsure = *big;
	beluga_unsure.name = "beluga?";
	beluga_unsure.gauge = small->gauge;
	return &beluga_unsure;
}

const struct board *const *board_get_sizes(void)
{
	static const struct board *const sizes[BOARD_SIZES] = { &board_beluga_41, &board_beluga };
	return board == sizes[0] || board == sizes[1] ? sizes : NULL;
}

static const struct board *by_panel(uint32_t w, uint32_t h)
{
	if (!w || !h)
		return NULL;
	for (unsigned i = 0; i < ARRAY_SIZE(boards); i++)
		if (w == boards[i]->panel.width &&
		    (h == boards[i]->panel.height || h == boards[i]->panel.height_alt))
			return boards[i];
	return NULL;
}

/* fdt_get_bootarg joins a repeated key's values with a slash. */
static bool first_is(const char *v, const char *name)
{
	size_t n = strlen(name);
	return !strncmp(v, name, n) && (!v[n] || v[n] == '/');
}

static bool has(const char *s, const char *word)
{
	size_t n = strlen(word);
	for (; *s; s++)
		if (!strncmp(s, word, n))
			return true;
	return false;
}

static const struct board *by_bootargs_8009(const void *fdt)
{
	uint32_t len;
	const char *args = fdt_prop(fdt, "/chosen", "bootargs", &len);
	char v[72];
	if (!args)
		return NULL;
	if (fdt_get_bootarg(args, len, "androidboot.hardware=", v, sizeof v)) {
		if (first_is(v, "sawshark"))
			return &board_sawfish;
		for (unsigned i = 0; i < ARRAY_SIZE(shared_8009); i++)
			if (first_is(v, shared_8009[i]->name))
				return shared_8009[i];
	}
	if (fdt_get_bootarg(args, len, "mdss_mdp3.panel=", v, sizeof v)) {
		if (has(v, "auo_x120"))
			return &board_ray;
		if (has(v, "auo_h139"))
			return &board_firefish;
	}
	return NULL;
}

static const struct board *by_panel_8009(uint32_t w, uint32_t h)
{
	for (unsigned i = 0; w && i < ARRAY_SIZE(shared_8009); i++)
		if (w == shared_8009[i]->panel.width && h == shared_8009[i]->panel.height)
			return shared_8009[i];
	return NULL;
}

static bool shared_tree(const struct board *b)
{
	for (unsigned i = 0; i < ARRAY_SIZE(shared_8009); i++)
		if (b == shared_8009[i])
			return true;
	return false;
}

static bool smelt_gauge_answers(void)
{
	const struct board *s = &board_smelt;
	uint8_t name[2];
	if (i2c_init(s->gauge.i2c.bus, s->gauge.i2c.sda, s->gauge.i2c.scl, s->gauge.i2c.func,
		     200000))
		return false;
	return !i2c_reg_read(s->gauge.i2c.bus, s->gauge.i2c.addr, MAX17050_DEVNAME, name, 2) &&
	       (name[0] | name[1] << 8) == MAX17050_DEVNAME_ID;
}

/* What the bootloader says about itself, this start and the panel it
 * lit. Logged only: each vendor's bootloader names these differently or
 * leaves them out. */
static const struct {
	const char *key, *label;
} logged_args[] = {
	{ "androidboot.bootloader=", "bootloader" },
	{ "androidboot.bootreason=", "reason" },
	{ "androidboot.rebootmode=", "rebootmode" },
	{ "qpnp-power-on.warm_boot=", "warm" },
	{ "androidboot.mode=", "mode" },
	{ "androidboot.alarmboot=", "alarm" },
	{ "HW_ID=", "hw" },
	{ "lge.rev=", "rev" },
	{ "androidboot.hwrev=", "hwrev" },
	{ "mdss_mdp.panel=", "panel" },
	{ "mdss_mdp3.panel=", "panel" },
};

static char args_line[200];

static struct {
	const char *key;
	char value[8];
} kept_args[] = {
	{ "androidboot.ots=", "" },
};

const char *boot_get_args(void)
{
	return args_line[0] ? args_line : NULL;
}

const char *boot_get_arg(const char *key)
{
	for (unsigned i = 0; i < ARRAY_SIZE(kept_args); i++)
		if (!strcmp(kept_args[i].key, key))
			return kept_args[i].value[0] ? kept_args[i].value : NULL;
	return NULL;
}

/* Copied out at once: sturgeon's tree is in the UI heap. */
static void read_bootargs(const void *fdt)
{
	uint32_t len;
	const char *args = fdt_is_valid(fdt) ? fdt_prop(fdt, "/chosen", "bootargs", &len) : NULL;
	args_line[0] = 0;
	for (unsigned i = 0; i < ARRAY_SIZE(kept_args); i++)
		kept_args[i].value[0] = 0;
	if (!args)
		return;
	for (unsigned i = 0; i < ARRAY_SIZE(kept_args); i++)
		fdt_get_bootarg(args, len, kept_args[i].key, kept_args[i].value,
				sizeof kept_args[i].value);
	char v[72];
	unsigned n = 0;
	for (unsigned i = 0; i < ARRAY_SIZE(logged_args) && n < sizeof args_line; i++) {
		if (!fdt_get_bootarg(args, len, logged_args[i].key, v, sizeof v))
			continue;
		const char *s = strchr(v, ',');
		s = s && !strncmp(s + 1, "mdss_dsi_", 9) ? s + 10 : v;
		n += (unsigned)snprintf(args_line + n, sizeof args_line - n, " %s=%s",
					logged_args[i].label, s);
	}
	if (!n && (!len || !args[0]))
		snprintf(args_line, sizeof args_line, " empty");
	else if (!n)
		snprintf(args_line, sizeof args_line, " none known in %.*s",
			 (int)(len < 150 ? len : 150), args);
	log_printf("bootargs:%s\n", args_line);

	char why[24], warm[4], line[40];
	if (fdt_get_bootarg(args, len, "androidboot.bootreason=", why, sizeof why)) {
		snprintf(line, sizeof line, ", bootloader says %s%s", why,
			 fdt_get_bootarg(args, len, "qpnp-power-on.warm_boot=", warm, sizeof warm) ?
				 " warm" :
				 "");
		boot_reason_add(line);
	}
}

static uint32_t boot_machtype;
static const void *boot_tree;

uint32_t boot_get_machtype(void)
{
	return boot_machtype;
}

const void *boot_get_tree(void)
{
	return boot_tree;
}

void board_detect(uint32_t machtype, const void *fdt)
{
	boot_machtype = machtype;
	boot_tree = fdt;
	uint32_t w = 0, h = 0;
	const char *model = fdt_is_valid(fdt) ? fdt_prop(fdt, "/", "model", NULL) : NULL;
	uint32_t platform = smem_read_hw_platform(), subtype = smem_read_hw_subtype();
	if (chip_is_429()) {
		if (fdt_is_valid(fdt) &&
		    (board = by_compatible(fdt, boards_429, ARRAY_SIZE(boards_429)))) {
			board_detected_by = "device tree";
		} else {
			board = bare_429();
			board_detected_by = "nothing, assumed";
			board_assumed = true;
		}
	} else if (chip == &chip_8009) {
		const struct board *b = NULL;
		if (fdt_is_valid(fdt) &&
		    (board = by_compatible(fdt, boards_8009, ARRAY_SIZE(boards_8009)))) {
			board_detected_by = "device tree";
			if (board == &board_beluga)
				board = beluga_size(fdt, &w, &h);
			else if (shared_tree(board)) {
				if ((b = by_bootargs_8009(fdt)))
					board_detected_by = "bootargs";
				else if (display_splash_size(&w, &h), (b = by_panel_8009(w, h)))
					board_detected_by = "panel size";
				if (b)
					board = b;
			}
		} else if (fdt_is_valid(fdt) && (board = by_bootargs_8009(fdt)))
			board_detected_by = "bootargs";
		else if (display_splash_size(&w, &h),
			 (b = by_panel_8009(w, h)) && b != &board_catfish) {
			board = b;
			board_detected_by = "panel size";
		} else if ((board = by_subtype(subtype)))
			board_detected_by = "SMEM";
		else {
			board = bare_8009();
			board_detected_by = "nothing, assumed";
			board_assumed = true;
		}
	} else if (display_splash_size(&w, &h), platform == board_smelt.smem_platform) {
		board = &board_smelt;
		board_detected_by = "SMEM";
	} else if (by_panel(w, h) == &board_smelt) {
		board = &board_smelt;
		board_detected_by = "panel size";
	} else if (!w && smelt_gauge_answers()) {
		board = &board_smelt;
		board_detected_by = "fuel gauge";
	} else if (fdt_is_valid(fdt) && (board = by_compatible(fdt, boards, ARRAY_SIZE(boards))))
		board_detected_by = "device tree";
	else if (platform == board_lenok.smem_platform) {
		board = &board_lenok;
		board_detected_by = "SMEM";
	} else if ((board = by_panel(w, h)))
		board_detected_by = "panel size";
	else {
		board = boards[0];
		board_detected_by = "nothing, assumed";
		board_assumed = true;
	}
	log_printf(
		"board: %s by %s (tree %08lx %s, machtype %lu, panel %lux%lu, platform %lu.%lu)\n",
		board->name, board_detected_by, (uint32_t)(uintptr_t)fdt, model ? model : "none",
		machtype, w, h, platform, subtype);
	read_bootargs(fdt);
}
