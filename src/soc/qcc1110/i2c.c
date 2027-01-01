/* The I2C master, polled, with everything on it at 400 kHz. A transfer
 * goes in words of up to four bytes, the first byte lowest. */
#include "asteroid.h"

#define I2C_CLK     (I2C_BASE + 0x00)
#define I2C_CMD     (I2C_BASE + 0x04)
#define I2C_XFER    (I2C_BASE + 0x08)
#define I2C_TX      (I2C_BASE + 0x0c)
#define I2C_RX      (I2C_BASE + 0x10)
#define I2C_STATUS  (I2C_BASE + 0x14)
#define I2C_IRQ_EN  (I2C_BASE + 0x1c)
#define I2C_IRQ_CLR (I2C_BASE + 0x20)

#define CLK_400KHZ   0x106u
#define CMD_START    BIT(16)
#define XFER_READ    BIT(17)
#define XFER_STOP    BIT(18)
#define ST_TX_REQ    BIT(0)
#define ST_RX_READY  BIT(2)
#define ST_DONE      BIT(4)
#define ST_ERRORS    0x6au
#define ST_ALL       0xffu
#define LENGTH_MAX   0xffffu
#define SLACK_US     5000
#define BYTE_US      30
#define RECOVER_CLKS 10

static bool ready, suspended;

static void set_pads(void)
{
	gpio_set(PAD_I2C_SCL, 1);
	gpio_set(PAD_I2C_SDA, 1);
	gpio_config(PAD_I2C_SCL, PAD_FUNC_BUS, GPIO_INPUT, GPIO_PULL_NONE, 2);
	gpio_config(PAD_I2C_SDA, PAD_FUNC_BUS, GPIO_INPUT, GPIO_PULL_NONE, 2);
}

/* Clocks out a device that was left in the middle of a byte. */
static void recover(void)
{
	gpio_config(PAD_I2C_SDA, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	gpio_config(PAD_I2C_SCL, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
	for (unsigned i = 0; i < RECOVER_CLKS; i++) {
		gpio_set(PAD_I2C_SCL, 0);
		delay_us(5);
		gpio_set(PAD_I2C_SCL, 1);
		delay_us(5);
	}
	set_pads();
}

static void start_master(void)
{
	/* The status shows only what is enabled here. The interrupt itself
	 * stays masked. */
	writel(ST_ALL, I2C_IRQ_EN);
	writel(ST_ALL, I2C_IRQ_CLR);
	writel(CLK_400KHZ, I2C_CLK);
}

int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	if (ready)
		return 0;
	set_pads();
	start_master();
	if (!gpio_get(PAD_I2C_SDA))
		recover();
	ready = true;
	return 0;
}

void i2c_suspend(void)
{
	if (!ready || suspended)
		return;
	gpio_config(PAD_I2C_SCL, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	gpio_config(PAD_I2C_SDA, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	suspended = true;
}

static void resume(void)
{
	start_master();
	set_pads();
	suspended = false;
}

static uint32_t pack_word(const uint8_t *buf, unsigned len)
{
	uint32_t word = 0;
	for (unsigned i = 0; i < 4 && i < len; i++)
		word |= (uint32_t)buf[i] << 8 * i;
	return word;
}

static void unpack_word(uint8_t *buf, unsigned len, uint32_t word)
{
	for (unsigned i = 0; i < 4 && i < len; i++)
		buf[i] = (uint8_t)(word >> 8 * i);
}

static unsigned step(unsigned done, unsigned len)
{
	return len - done < 4 ? len : done + 4;
}

static int check_progress(uint32_t start_t, unsigned len)
{
	if (readl(I2C_STATUS) & ST_ERRORS)
		return -ENODEV;
	return time_us() - start_t > SLACK_US + len * BYTE_US ? -ETIMEDOUT : 0;
}

static int send_bytes(uint32_t xfer, const uint8_t *buf, unsigned len)
{
	writel(ST_ALL, I2C_IRQ_CLR);
	writel(xfer, I2C_XFER);
	writel(pack_word(buf, len), I2C_TX);
	unsigned done = step(0, len);
	uint32_t start_t = time_us();
	writel(CMD_START | len, I2C_CMD);
	while (!(readl(I2C_STATUS) & ST_DONE)) {
		int ret = check_progress(start_t, len);
		if (ret)
			return ret;
		if (done < len && (readl(I2C_STATUS) & ST_TX_REQ)) {
			writel(ST_TX_REQ, I2C_IRQ_CLR);
			writel(pack_word(buf + done, len - done), I2C_TX);
			done = step(done, len);
		}
	}
	return readl(I2C_STATUS) & ST_ERRORS ? -ENODEV : 0;
}

static int receive_bytes(uint8_t addr, uint8_t *buf, unsigned len)
{
	writel(ST_ALL, I2C_IRQ_CLR);
	writel(XFER_READ | XFER_STOP | addr, I2C_XFER);
	uint32_t start_t = time_us();
	writel(CMD_START | len, I2C_CMD);
	for (unsigned done = 0; done < len;) {
		uint32_t status = readl(I2C_STATUS);
		if (status & ST_ERRORS)
			return -ENODEV;
		/* The end of the transfer may come with its last word. */
		if (status & (ST_RX_READY | ST_DONE)) {
			uint32_t word = readl(I2C_RX);
			writel(ST_RX_READY, I2C_IRQ_CLR);
			unpack_word(buf + done, len - done, word);
			done = step(done, len);
			continue;
		}
		int ret = check_progress(start_t, len);
		if (ret)
			return ret;
	}
	return 0;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *write_buf, unsigned write_len,
	     uint8_t *read_buf, unsigned read_len)
{
	if (!ready || write_len > LENGTH_MAX || read_len > LENGTH_MAX || (!write_len && !read_len))
		return -EINVAL;
	if (suspended)
		resume();
	int ret = 0;
	if (write_len)
		ret = send_bytes(addr | (read_len ? 0 : XFER_STOP), write_buf, write_len);
	if (!ret && read_len)
		ret = receive_bytes(addr, read_buf, read_len);
	writel(ST_ALL, I2C_IRQ_CLR);
	if (ret == -ETIMEDOUT || (ret && !gpio_get(PAD_I2C_SDA)))
		recover();
	return ret;
}
