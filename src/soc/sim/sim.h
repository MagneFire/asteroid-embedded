#ifndef SIM_H
#define SIM_H
#include <stdbool.h>
#include <stdint.h>

struct sim_options {
	unsigned width, height;
	int scale;
	const char *state;
	bool round, headless;
};

extern struct sim_options sim;

void sim_board_setup(void);
void sim_key_power(bool down);
void sim_board_poll(void);
void sim_crown_turn(int counts);

bool sim_window_open(void);
void sim_window_dirty(void);
bool sim_window_pump(void);
void sim_window_close(void);

const uint16_t *sim_frame(void);
void sim_panel(bool *on, bool *dim, unsigned *brightness);
bool sim_png(const char *path);

void sim_touch(int kind, int x, int y);

void sim_console_start(void);
#endif
