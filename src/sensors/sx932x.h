/* beluga's SX932x capacitive sensor, as the wear sensor (wear_sx932x). */
#ifndef SX932X_H
#define SX932X_H
#include <stdbool.h>
#include <stdint.h>

#define SX932X_STAT0      0x01
#define SX932X_STAT2      0x03
#define SX932X_IRQ_MSK    0x05
#define SX932X_GNRL_CTRL1 0x11
#define SX932X_PHASE_SEL  0x60
#define SX932X_USEFUL     0x61
#define SX932X_DIFF       0x65
#define SX932X_RESET      0x9f
#define SX932X_WHOAMI     0xfa
#define SX932X_RESET_CODE 0xde
/* The phases the vendor's setup scans; STAT2's bits for the phases
 * still compensating; GNRL_CTRL1 with none scanned, as the vendor's
 * setup writes it before turning them on. */
#define SX932X_PHASES    0x06
#define SX932X_COMPSTAT  0x0f
#define SX932X_CTRL1_OFF 0x20

bool sx932x_is_id_ok(uint8_t chip);
/* STAT0's proximity bits: 1 worn, 0 not. */
int sx932x_worn(uint8_t stat0);
#endif
