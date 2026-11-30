/* Sony's trim area, the raw "ta" partition: blocks of 128 KiB, each
 * with a header checked by Adler-32 over its first 2 KiB, then units of
 * an id, a size and a payload. */
#ifndef SONY_TA_H
#define SONY_TA_H
#include <stdbool.h>
#include <stdint.h>

#define SONY_TA_MAGIC      0x3bf8e9c1u
#define SONY_TA_UNIT_BT    2568u
#define SONY_TA_E_HEADER   (-1)
#define SONY_TA_E_HASH     (-2)
#define SONY_TA_E_NOUNIT   (-3)
#define SONY_TA_E_TOOLARGE (-4)

/* The newest live copy of a unit in one block: its payload copied to
 * out and its size, or one of the errors. */
int sony_ta_find_unit(const uint8_t *block, uint32_t block_len, uint32_t unit_id, uint8_t *out,
		      uint32_t max_len);
/* The factory BD_ADDR from the TA partition, most significant byte
 * first. */
bool sony_ta_read_bt_addr(uint8_t addr[6]);
#endif
