#ifndef USB_H
#define USB_H
#include <stdbool.h>
#include <stdint.h>

void usb_init(const char *serialno);
void usb_cable(bool present);
void usb_retry_soon(void);
void usb_stop(void);
uint32_t usb_get_next_ms(void);
bool dcd_is_stuck(void);
void usb_pass(void);
void usb_poll(void);
bool usb_is_connected(void);
/* A computer is on the cable, not just a charger. */
bool usb_has_host(void);
bool usb_is_resting(void);
/* Each pass, right before the wait that asks usb_is_busy. */
void usb_stall_poll(void);
bool usb_is_busy(void);
void usb_stats(uint32_t *received, uint32_t *sent);
#endif
