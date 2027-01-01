/* The SPI master with the motion sensor on it, polled, at 10 MHz in mode
 * 0. It sends or receives, never both, and holds the chip select from one
 * to the other. */
#include "asteroid.h"

#define SPI_CLK     (SPI_MASTER_BASE + 0x00)
#define SPI_CMD     (SPI_MASTER_BASE + 0x04)
#define SPI_XFER    (SPI_MASTER_BASE + 0x08)
#define SPI_TX      (SPI_MASTER_BASE + 0x0c)
#define SPI_RX      (SPI_MASTER_BASE + 0x10)
#define SPI_STATUS  (SPI_MASTER_BASE + 0x14)
#define SPI_IRQ_EN  (SPI_MASTER_BASE + 0x1c)
#define SPI_IRQ_CLR (SPI_MASTER_BASE + 0x20)
#define SPI_TX_CTRL (SPI_MASTER_BASE + 0x2c)
#define SPI_SELECT  0x40010414u

#define CLK_10MHZ     0x101u
#define CMD_START     BIT(20)
#define CMD_HOLD      BIT(21)
#define XFER_TX       0x20u
#define XFER_RX       0x10u
#define TX_CTRL_START 0x180u
#define ST_RX_READY   BIT(3)
#define ST_RX_ERROR   BIT(5)
#define ST_DONE       BIT(6)
#define ST_ALL        0x7fu
#define LENGTH_MAX    0x1ffffu
#define SLACK_US      2000
#define BYTE_US       2

static bool ready;

static void init_master(void)
{
	gpio_config(PAD_SPI_MISO, PAD_FUNC_BUS, GPIO_INPUT, GPIO_PULL_DOWN, 10);
	gpio_config(PAD_SPI_MOSI, PAD_FUNC_BUS, GPIO_INPUT, GPIO_PULL_NONE, 10);
	gpio_config(PAD_SPI_CLK, PAD_FUNC_BUS, GPIO_INPUT, GPIO_PULL_NONE, 10);
	gpio_config(PAD_IMU_CS, PAD_FUNC_BUS, GPIO_INPUT, GPIO_PULL_NONE, 10);
	writel(1, SPI_SELECT);
	/* The status shows only what is enabled here. The interrupt itself
	 * stays masked. */
	writel(ST_ALL, SPI_IRQ_EN);
	ready = true;
}

/* A low select would keep the sensor listening. */
void spi_suspend(void)
{
	if (!ready)
		return;
	gpio_set(PAD_IMU_CS, 1);
	gpio_config(PAD_IMU_CS, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	gpio_config(PAD_SPI_CLK, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	gpio_config(PAD_SPI_MOSI, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	gpio_config(PAD_SPI_MISO, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	ready = false;
}

static uint32_t pack_word(const uint8_t *buf, unsigned len)
{
	uint32_t word = 0;
	for (unsigned i = 0; i < 4 && i < len; i++)
		word |= (uint32_t)buf[i] << 8 * i;
	return word;
}

static bool is_late(uint32_t start_t, unsigned len)
{
	return time_us() - start_t > SLACK_US + len * BYTE_US;
}

/* One command for each word: in a longer one the request for the next word
 * also shows while there is no room for it, and the word is lost. */
static int send_bytes(const uint8_t *buf, unsigned len, uint32_t hold)
{
	writel(TX_CTRL_START, SPI_TX_CTRL);
	writel(XFER_TX, SPI_XFER);
	for (unsigned done = 0; done < len; done += 4) {
		unsigned count = len - done < 4 ? len - done : 4;
		writel(pack_word(buf + done, count), SPI_TX);
		writel(ST_ALL, SPI_IRQ_CLR);
		uint32_t start_t = time_us();
		writel(CMD_START | (done + count < len ? CMD_HOLD : hold) | count << 3, SPI_CMD);
		while (!(readl(SPI_STATUS) & ST_DONE))
			if (is_late(start_t, count))
				return -ETIMEDOUT;
	}
	return 0;
}

static int receive_bytes(uint8_t *buf, unsigned len)
{
	writel(XFER_RX, SPI_XFER);
	writel(0, SPI_TX);
	/* What the sending left in the FIFO. */
	(void)readl(SPI_RX);
	(void)readl(SPI_RX);
	writel(ST_ALL, SPI_IRQ_CLR);
	uint32_t start_t = time_us();
	writel(CMD_START | len << 3, SPI_CMD);
	for (unsigned done = 0; done < len;) {
		uint32_t status = readl(SPI_STATUS);
		if (status & ST_RX_ERROR)
			return -EIO;
		if (status & (ST_RX_READY | ST_DONE)) {
			uint32_t word = readl(SPI_RX);
			writel(ST_RX_READY, SPI_IRQ_CLR);
			for (unsigned i = 0; i < 4 && done < len; i++)
				buf[done++] = (uint8_t)(word >> 8 * i);
		} else if (is_late(start_t, len)) {
			return -ETIMEDOUT;
		}
	}
	return 0;
}

int spi_write_read(const uint8_t *write_buf, unsigned write_len, uint8_t *read_buf,
		   unsigned read_len)
{
	if (!write_len || write_len > LENGTH_MAX || read_len > LENGTH_MAX)
		return -EINVAL;
	if (!ready)
		init_master();
	writel(0, SPI_CMD);
	writel(0, SPI_CLK);
	writel(0, SPI_XFER);
	writel(CLK_10MHZ, SPI_CLK);
	int ret = send_bytes(write_buf, write_len, read_len ? CMD_HOLD : 0);
	if (!ret && read_len)
		ret = receive_bytes(read_buf, read_len);
	if (ret)
		writel(0, SPI_CMD);
	writel(ST_ALL, SPI_IRQ_CLR);
	return ret;
}
