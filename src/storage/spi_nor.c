/* A JEDEC SPI NOR flash with 3-byte addresses, such as the GD25Q and W25Q. */
#include "asteroid.h"
#include "spi_nor.h"

#define CMD_PAGE_PROGRAM 0x02
#define CMD_READ         0x03
#define CMD_READ_STATUS  0x05
#define CMD_WRITE_ENABLE 0x06
#define CMD_SECTOR_ERASE 0x20
#define CMD_READ_ID      0x9f
#define CMD_RELEASE      0xab
#define CMD_POWER_DOWN   0xb9

#define STATUS_WIP BIT(0)
#define MFR_GIGA   0xc8
#define MFR_WINB   0xef
/* The longest erase of a sector is 400 ms in either family. */
#define BUSY_MS 1000u
/* Release takes 30 us at most; the vendor's firmware waits longer too. */
#define RELEASE_US 1000u
/* The IO masters move 4095 bytes at most in one transfer. */
#define READ_MAX 2048u

static int command(struct spi_nor *flash, uint8_t cmd)
{
	return flash->xfer(&cmd, 1, NULL, NULL, 0);
}

static int wake(struct spi_nor *flash)
{
	if (flash->awake)
		return 0;
	int ret = command(flash, CMD_RELEASE);
	if (ret)
		return ret;
	delay_us(RELEASE_US);
	flash->awake = true;
	return 0;
}

static int wait_ready(struct spi_nor *flash)
{
	uint8_t cmd = CMD_READ_STATUS, status;
	uint32_t start_t = time_ms();
	for (;;) {
		int ret = flash->xfer(&cmd, 1, NULL, &status, 1);
		if (ret)
			return ret;
		if (!(status & STATUS_WIP))
			return 0;
		if (time_ms() - start_t > BUSY_MS)
			return -ETIMEDOUT;
		delay_us(100);
	}
}

static bool inside(const struct spi_nor *flash, uint32_t off, uint32_t len)
{
	return off <= flash->size && len <= flash->size - off;
}

static void header(uint8_t *hdr, uint8_t cmd, uint32_t off)
{
	hdr[0] = cmd;
	hdr[1] = (uint8_t)(off >> 16);
	hdr[2] = (uint8_t)(off >> 8);
	hdr[3] = (uint8_t)off;
}

int spi_nor_probe(struct spi_nor *flash)
{
	uint8_t cmd = CMD_READ_ID;
	flash->size = 0;
	flash->awake = false;
	int ret = wake(flash);
	if (!ret)
		ret = flash->xfer(&cmd, 1, NULL, flash->jedec_id, 3);
	if (ret)
		return ret;
	if ((flash->jedec_id[0] != MFR_GIGA && flash->jedec_id[0] != MFR_WINB) ||
	    flash->jedec_id[2] < 0x16 || flash->jedec_id[2] > 0x19)
		return -ENODEV;
	if (flash->jedec_id[2] > 0x18)
		return -EINVAL;
	flash->size = 1u << flash->jedec_id[2];
	return 0;
}

int spi_nor_read(struct spi_nor *flash, uint32_t off, void *buf, uint32_t len)
{
	if (!inside(flash, off, len))
		return -EINVAL;
	int ret = wake(flash);
	for (uint8_t *dest = buf; !ret && len;) {
		uint32_t chunk = len < READ_MAX ? len : READ_MAX;
		uint8_t hdr[4];
		header(hdr, CMD_READ, off);
		ret = flash->xfer(hdr, 4, NULL, dest, chunk);
		off += chunk;
		dest += chunk;
		len -= chunk;
	}
	return ret;
}

static int change(struct spi_nor *flash, uint8_t cmd, uint32_t off, const void *data, unsigned len)
{
	uint8_t hdr[4];
	header(hdr, cmd, off);
	int ret = command(flash, CMD_WRITE_ENABLE);
	if (!ret)
		ret = flash->xfer(hdr, 4, data, NULL, len);
	return ret ? ret : wait_ready(flash);
}

int spi_nor_erase(struct spi_nor *flash, uint32_t off, uint32_t len)
{
	if (!inside(flash, off, len) || (off | len) % SPI_NOR_SECTOR)
		return -EINVAL;
	int ret = wake(flash);
	for (; !ret && len; off += SPI_NOR_SECTOR, len -= SPI_NOR_SECTOR) {
		wdt_feed();
		ret = change(flash, CMD_SECTOR_ERASE, off, NULL, 0);
	}
	return ret;
}

int spi_nor_write(struct spi_nor *flash, uint32_t off, const void *buf, uint32_t len)
{
	if (!inside(flash, off, len))
		return -EINVAL;
	int ret = wake(flash);
	for (const uint8_t *src = buf; !ret && len;) {
		uint32_t chunk = SPI_NOR_PAGE - off % SPI_NOR_PAGE;
		if (chunk > len)
			chunk = len;
		ret = change(flash, CMD_PAGE_PROGRAM, off, src, chunk);
		off += chunk;
		src += chunk;
		len -= chunk;
	}
	return ret;
}

int spi_nor_power_down(struct spi_nor *flash)
{
	if (!flash->awake)
		return 0;
	int ret = command(flash, CMD_POWER_DOWN);
	if (!ret)
		flash->awake = false;
	return ret;
}
