#include "asteroid.h"
#include "board/board.h"
#include "input/tma525_proto.h"

void board_check_touch(const struct tma525_sysinfo *info)
{
	const struct board *const *sizes = board_get_sizes(), *fits = NULL;
	if (!sizes)
		return;
	for (unsigned i = 0; i < BOARD_SIZES && !fits; i++)
		if (tma525_fits_panel(info, sizes[i]->panel.width, sizes[i]->panel.height))
			fits = sizes[i];
	if (fits == board)
		log_printf("board: touch %ux%u agrees with %s\n", info->res_x, info->res_y,
			   board->name);
	else if (fits)
		log_printf(
			"board: warning: touch %ux%u fits the %ux%u panel, keeping %ux%u by %s\n",
			info->res_x, info->res_y, fits->panel.width, fits->panel.height,
			board->panel.width, board->panel.height, board_detected_by);
	else
		log_printf("board: touch %ux%u fits neither size, keeping %s\n", info->res_x,
			   info->res_y, board->name);
}
