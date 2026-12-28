#ifndef SIM_H
#define SIM_H
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>

struct sim_options {
	unsigned width, height;
	int scale, adb_port;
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

const uint16_t *sim_get_frame(void);
void sim_panel(bool *on, bool *dim, unsigned *brightness);
bool sim_png(const char *path);

void sim_touch(int kind, int x, int y);

unsigned adb_tcp_fds(struct pollfd *fds, unsigned max);
void adb_tcp_ready(const struct pollfd *fds, unsigned count);
void adb_tcp_close(void);

void sim_poll(void);
void sim_console_start(void);
#endif
