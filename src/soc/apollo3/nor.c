/* The vendor's setup: IOM4 at 24 MHz in mode 0, chip select 2 on pad 37. */
#include "asteroid.h"
#include "board/board.h"
#include "storage/spi_nor.h"

#define BUS    4
#define CS     2
#define CS_PAD 37

/* clang-format off */
static const struct board_mcu_pad pads[] = {
	{ 39, 5, PAD_INPUT | PAD_STRONG },
	{ 40, 5, PAD_INPUT },
	{ 44, 5, PAD_STRONG },
	{ CS_PAD, 1, PAD_NCE(1) },
	{ 0, 0xff, 0 },
};
/* clang-format on */

static int xfer(const uint8_t *hdr, unsigned hdr_len, const void *out_buf, void *in_buf,
		unsigned len)
{
	int ret = iom_spi_write(BUS, CS, hdr, hdr_len, len != 0);
	if (!ret && len)
		ret = in_buf ? iom_spi_read(BUS, CS, in_buf, len, false) :
			       iom_spi_write(BUS, CS, out_buf, len, false);
	return ret;
}

static struct spi_nor nor = { .xfer = xfer };

static void open(void)
{
	iom_spi_init(BUS, 24000000, 0);
	for (const struct board_mcu_pad *pad = pads; pad->func != 0xff; pad++)
		pad_set(pad);
}

static int close(int ret)
{
	int power_down_ret = ret ? 0 : spi_nor_power_down(&nor);
	gpio_set(CS_PAD, 1);
	gpio_config(CS_PAD, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	for (const struct board_mcu_pad *pad = pads; pad->func != 0xff; pad++)
		if (pad->pad != CS_PAD)
			pad_config(pad->pad, PAD_FUNC_GPIO, 0);
	iom_stop(BUS);
	return ret ? ret : power_down_ret;
}

void nor_init(void)
{
	open();
	int ret = close(spi_nor_probe(&nor));
	log_printf("nor: id %02x %02x %02x, %u MiB%s\n", nor.jedec_id[0], nor.jedec_id[1],
		   nor.jedec_id[2], (unsigned)(nor.size >> 20), ret ? ", not usable" : "");
}

uint32_t nor_get_size(void)
{
	return nor.size;
}

int nor_read(uint32_t off, void *buf, uint32_t len)
{
	if (!nor.size)
		return -ENODEV;
	open();
	return close(spi_nor_read(&nor, off, buf, len));
}

int nor_erase(uint32_t off, uint32_t len)
{
	if (!nor.size)
		return -ENODEV;
	open();
	return close(spi_nor_erase(&nor, off, len));
}

int nor_write(uint32_t off, const void *buf, uint32_t len)
{
	if (!nor.size)
		return -ENODEV;
	open();
	return close(spi_nor_write(&nor, off, buf, len));
}
