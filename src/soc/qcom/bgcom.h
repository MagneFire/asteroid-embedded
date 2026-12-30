/* The BG coprocessor's SPI slave: its registers and the two FIFOs
 * between it and us. The secure world drives the same bus, so it is
 * only ours between bgcom_open and bgcom_close. Lengths are in 32-bit
 * words. */
#ifndef BGCOM_H
#define BGCOM_H
#include <stdbool.h>
#include <stdint.h>

struct bgcom_state {
	uint32_t status;
	uint32_t to_read;  /* words waiting for us */
	uint32_t to_write; /* words that fit in the BG's FIFO */
};

int bgcom_open(void) __attribute__((warn_unused_result));
void bgcom_close(void);
/* Wakes the BG if it sleeps. */
int bgcom_read_state(struct bgcom_state *state) __attribute__((warn_unused_result));
int bgcom_read_fifo(uint32_t *words, uint32_t count) __attribute__((warn_unused_result));
int bgcom_write_fifo(const uint32_t *words, uint32_t count) __attribute__((warn_unused_result));
#endif
