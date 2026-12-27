#ifndef MAX77836_H
#define MAX77836_H
#include <stdbool.h>
#include <stdint.h>

#define MAX77836_MUIC_ADDR 0x25
#define MAX77836_PMIC_ADDR 0x23

#define MAX77836_DEVICEID 0x00
#define MAX77836_STATUS2  0x05
#define MAX77836_STATUS3  0x06
#define MAX77836_CHGCTRL1 0x0f
#define MAX77836_CHGCTRL2 0x10
#define MAX77836_CHGCTRL3 0x11
#define MAX77836_CHGCTRL4 0x12
#define MAX77836_CHGCTRL5 0x13
#define MAX77836_CHGCTRL6 0x14
#define MAX77836_CHGCTRL7 0x15

#define MAX77836_STATUS2_VBVOLT 0x40
#define MAX77836_STATUS2_CHGTYP 0x07
#define MAX77836_STATUS3_EOC    0x01
#define MAX77836_STATUS3_OVP    0x04
#define MAX77836_STATUS3_CHGERR 0x08
#define MAX77836_CHGCTRL2_ON    0xc0 /* VCHGR_RC and MBCHOSTEN */
#define MAX77836_VENDOR_MAXIM   5

int max77836_probe(uint8_t *id);
bool max77836_init(void);
bool max77836_present(void);
bool max77836_is_on_usb(void);
int max77836_read(uint8_t addr, uint8_t reg, uint8_t *buf, unsigned len);
int max77836_write(uint8_t addr, uint8_t reg, uint8_t value);
int max77836_update(uint8_t addr, uint8_t reg, uint8_t mask, uint8_t value);
/* voltage_uv 0 leaves the voltage as it is. */
int max77836_ldo(unsigned ldo, bool on, uint32_t voltage_uv);
uint32_t max77836_errors(void);
#endif
