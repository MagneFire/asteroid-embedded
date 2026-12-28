#ifndef RAYDIUM_H
#define RAYDIUM_H
#include <stdbool.h>
#include <stdint.h>

#define RAYDIUM_REG_STATUS      0x00
#define RAYDIUM_REG_POINTS      0x01
#define RAYDIUM_REG_HOST_CMD    0x02
#define RAYDIUM_REG_PALM_STATUS 0x05
#define RAYDIUM_REG_FW_VERSION  0x06
#define RAYDIUM_REG_PANEL       0x07
#define RAYDIUM_REG_PDA_CFG     0x09
#define RAYDIUM_REG_PAGE        0x0a

#define RAYDIUM_PAGE_0 0x00
/* The next access goes to the address set with RAYDIUM_REG_PDA_CFG. */
#define RAYDIUM_PAGE_PDA 0x0a

#define RAYDIUM_HOST_CMD_PWR_SLEEP 0x30
#define RAYDIUM_CHECK_I2C_ADDR     0x500009bc
#define RAYDIUM_PDA_ENABLE         0x80
#define RAYDIUM_PDA_WORD           0x40
#define RAYDIUM_PDA2_DISABLE       0x20
/* The address that takes a PDA address straight, without PDA2. */
#define RAYDIUM_I2C_EID      0x5a
#define RAYDIUM_PDA_ADDR_LEN 4
#define RAYDIUM_CORE_ADDR    0x5000000c

#define RAYDIUM_STATUS_LEN  2
#define RAYDIUM_POINT_LEN   11
#define RAYDIUM_MAX_POINTS  2
#define RAYDIUM_POINTS_LEN  (RAYDIUM_MAX_POINTS * RAYDIUM_POINT_LEN)
#define RAYDIUM_PAGE_LEN    2
#define RAYDIUM_PDA_CFG_LEN 5

#define RAYDIUM_TAP_QUIET_MS 1000

struct raydium_point {
	uint8_t id;
	uint16_t x, y, pressure, wx, wy;
};

struct raydium_report {
	bool fresh;
	bool bad;
	bool palm;
	unsigned count;
	struct raydium_point points[RAYDIUM_MAX_POINTS];
};

struct raydium_wake {
	uint32_t interrupts, taps, last_t;
};

void raydium_parse(const uint8_t *status, const uint8_t *points, uint8_t palm,
		   struct raydium_report *report);
unsigned raydium_points_len(const uint8_t *status);
const struct raydium_point *raydium_follow(const struct raydium_report *report, int id);
int raydium_scale(unsigned value, unsigned span, unsigned size);
void raydium_page(uint8_t page, uint8_t *out);
void raydium_pda_cfg(uint32_t addr, uint8_t mode, uint8_t *out);
void raydium_pda_addr(uint32_t addr, uint8_t mode, uint8_t *out);
uint32_t raydium_fw_version(const uint8_t *buf);
bool raydium_wake_irq(struct raydium_wake *wake, uint32_t now);
#endif
