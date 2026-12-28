#include <errno.h>
#include "dsim_pkt.h"

uint32_t dsim_header(uint8_t type, uint8_t d0, uint8_t d1)
{
	return (uint32_t)d1 << 16 | (uint32_t)d0 << 8 | (type & 0x3fu);
}

int dsim_dcs_packet(const uint8_t *d, unsigned n, uint32_t *header,
		    uint32_t words[DSIM_PAYLOAD_WORDS])
{
	if (!n || n > DSIM_PAYLOAD_MAX)
		return -EINVAL;
	if (n == 1) {
		*header = dsim_header(DSI_DCS_SHORT, d[0], 0);
		return 0;
	}
	if (n == 2) {
		*header = dsim_header(DSI_DCS_SHORT_PARAM, d[0], d[1]);
		return 0;
	}
	unsigned nw = (n + 3) / 4;
	for (unsigned w = 0; w < nw; w++) {
		uint32_t v = 0;
		for (unsigned b = 0; b < 4 && w * 4 + b < n; b++)
			v |= (uint32_t)d[w * 4 + b] << (8 * b);
		words[w] = v;
	}
	*header = dsim_header(DSI_DCS_LONG, (uint8_t)n, (uint8_t)(n >> 8));
	return (int)nw;
}

int dsim_rx_parse(const uint32_t *fifo, unsigned nwords, uint8_t *buf, unsigned want)
{
	if (!nwords)
		return -EIO;
	uint32_t h = fifo[0];
	switch (h & 0x3fu) {
	case DSI_RX_DCS_SHORT_2:
		if (want >= 2)
			buf[1] = (uint8_t)(h >> 16);
		if (want >= 1)
			buf[0] = (uint8_t)(h >> 8);
		return want < 2 ? (int)want : 2;
	case DSI_RX_DCS_SHORT_1:
		if (want >= 1)
			buf[0] = (uint8_t)(h >> 8);
		return want < 1 ? 0 : 1;
	case DSI_RX_DCS_LONG: {
		unsigned len = (h >> 8) & 0xffffu;
		if (len > want)
			len = want;
		if (len > (nwords - 1) * 4)
			return -EIO;
		for (unsigned i = 0; i < len; i++)
			buf[i] = (uint8_t)(fifo[1 + i / 4] >> (8 * (i % 4)));
		return (int)len;
	}
	default:
		return -EIO;
	}
}
