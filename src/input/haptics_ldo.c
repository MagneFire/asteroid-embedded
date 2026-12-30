/* A vibration motor that runs while its supply is on. */
#include "asteroid.h"
#include "board/board.h"

static bool ldo_init(void)
{
	return board->motor_pins.ldo != 0;
}

static void ldo_set(bool on)
{
	if (on) {
		if (!regulator_enable(board->motor_pins.ldo, board->motor_pins.ldo_uv))
			return;
		log_printf("haptics: ldo %u on not acknowledged\n", board->motor_pins.ldo);
	}
	regulator_disable(board->motor_pins.ldo);
}

const struct motor_driver motor_ldo = { .init = ldo_init, .set = ldo_set };
