#ifndef SPI_NOR_H
#define SPI_NOR_H
#include <stdbool.h>
#include <stdint.h>

#define SPI_NOR_SECTOR 4096u
#define SPI_NOR_PAGE   256u

/* One chip select: hdr out, then len bytes from out_buf or into in_buf. */
typedef int (*spi_nor_xfer_fn)(const uint8_t *hdr, unsigned hdr_len, const void *out_buf,
			       void *in_buf, unsigned len);

struct spi_nor {
	spi_nor_xfer_fn xfer;
	uint8_t jedec_id[3];
	uint32_t size;
	bool awake;
};

/* -ENODEV for an unknown chip, -EINVAL for one past 16 MiB, which needs
 * 4-byte addresses. */
int spi_nor_probe(struct spi_nor *flash);
int spi_nor_read(struct spi_nor *flash, uint32_t off, void *buf, uint32_t len);
/* Whole sectors only. */
int spi_nor_erase(struct spi_nor *flash, uint32_t off, uint32_t len);
/* Only into erased bytes. */
int spi_nor_write(struct spi_nor *flash, uint32_t off, const void *buf, uint32_t len);
int spi_nor_power_down(struct spi_nor *flash);
#endif
