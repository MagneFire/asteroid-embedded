/* u-boot names no board, so the chips tell. */
#include "asteroid.h"
#include "board/board.h"
#include "board_rev.h"
#include "soc/max77836.h"
#include "log.h"

const struct board *board = &board_rinato;
const char *board_detected_by = "nothing, assumed";
bool board_assumed;

static char reason[112] = "no boot reason";
static const uint8_t straps[BOARD_REV_STRAPS] = { GPE1(7), GPE2(0), GPE2(1), GPE2(2) };

const char *boot_get_reason(void)
{
	return reason;
}

const char *boot_get_args(void)
{
	return NULL;
}

static unsigned rev_read(void)
{
	unsigned level[BOARD_REV_STRAPS];
	for (unsigned i = 0; i < BOARD_REV_STRAPS; i++) {
		gpio_config(straps[i], 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
		level[i] = gpio_get(straps[i]);
	}
	return board_rev(level);
}

void board_detect(uint32_t machtype, const void *fdt)
{
	unsigned rev = rev_read();
	board = rev >= BOARD_REV_NEO ? &board_rinato_neo : &board_rinato;
	uint8_t id;
	int muic = max77836_probe(&id);
	bool pmic = s2mps14_init(rev);
	if (!muic && pmic)
		board_detected_by = "its chips";
	else
		board_assumed = true;
	log_printf("board: MAX77836 %s (%d, id %02x), S2MPS14 %s\n", muic ? "missing" : "found",
		   muic, id, pmic ? "found" : "missing");
	reboot_last_reset(reason, sizeof reason);
	log_printf("board: %s by %s, rev %u (machtype %lu)\n", board->name, board_detected_by, rev,
		   machtype);
}
