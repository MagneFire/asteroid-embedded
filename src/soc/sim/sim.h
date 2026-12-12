#ifndef SIM_H
#define SIM_H
#include <stdbool.h>
#include <stdint.h>

struct sim_options {
	unsigned width, height;
	const char *state;
	bool round;
};

extern struct sim_options sim;

void sim_board_setup(void);
void sim_key_power(bool down);
void sim_board_poll(void);

bool sim_png(const char *path);

void sim_console_start(void);
#endif
