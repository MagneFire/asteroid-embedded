/* The display subsystem under the panel's driver: power and clocks,
 * DSI packets either way on virtual channel 0, and frames from memory
 * to the panel's. */
#ifndef DSS_H
#define DSS_H
#include <stdbool.h>
#include <stdint.h>

/* The DSI lanes while the display subsystem is off: without power, or in
 * their ultra low power state. */
enum dss_lanes {
	DSS_LANES_OFF,
	DSS_LANES_ULPS
};

/* Up for a frame of this size, in low power mode, with the lanes as
 * dss_disable left them. */
bool dss_enable(uint32_t width, uint32_t height, enum dss_lanes lanes);
void dss_disable(enum dss_lanes lanes);
void dsi_high_speed(bool on);

/* A DCS packet is the command, then its parameters. */
enum dsi_type {
	DSI_DCS,
	DSI_GENERIC
};

/* DSI_SYNC waits for the panel to take the bus and give it back, which
 * it does once it has dealt with the packet. */
enum dsi_wait {
	DSI_NO_WAIT,
	DSI_SYNC
};

int dsi_write(enum dsi_type type, const uint8_t *data, unsigned len, enum dsi_wait wait);
int dsi_sync(void);
int dsi_read(enum dsi_type type, const uint8_t *req, uint8_t *buf, unsigned len);
bool dss_frame_start(const uint32_t *buf, bool wait_te);
bool dss_take_frame_done(void) __attribute__((warn_unused_result));
void dss_frame_abort(void);
/* Sleeps until the frame-done event, or any other interrupt, unless it
 * came already. */
void dss_frame_sleep(void);
#endif
