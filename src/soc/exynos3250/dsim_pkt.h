#ifndef DSIM_PKT_H
#define DSIM_PKT_H
#include <stdint.h>

#define DSI_DCS_SHORT       0x05u
#define DSI_DCS_SHORT_PARAM 0x15u
#define DSI_DCS_READ        0x06u
#define DSI_MAX_RETURN      0x37u
#define DSI_DCS_LONG        0x39u
#define DSI_RX_DCS_SHORT_1  0x21u
#define DSI_RX_DCS_SHORT_2  0x22u
#define DSI_RX_DCS_LONG     0x1cu
#define DSIM_RX_FIFO_EMPTY  0x30800002u
#define DSIM_PAYLOAD_MAX    68u
#define DSIM_PAYLOAD_WORDS  (DSIM_PAYLOAD_MAX / 4)

uint32_t dsim_header(uint8_t type, uint8_t data0, uint8_t data1);
int dsim_dcs_packet(const uint8_t *data, unsigned len, uint32_t *header,
		    uint32_t words[DSIM_PAYLOAD_WORDS]);
int dsim_rx_parse(const uint32_t *fifo, unsigned nwords, uint8_t *buf, unsigned want);
#endif
