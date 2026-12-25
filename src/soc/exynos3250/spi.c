/* SPI0 as a master, polled. The packet count makes it clock exactly the bytes asked for. */
#include "asteroid.h"
#include "spi_div.h"

#define CH_CFG      0x00
#define MODE_CFG    0x08
#define SLAVE_SEL   0x0c
#define INT_EN      0x10
#define STATUS      0x14
#define TX_DATA     0x18
#define RX_DATA     0x1c
#define PACKET_CNT  0x20
#define PENDING_CLR 0x24
#define SWAP_CFG    0x28
#define FB_CLK      0x2c

#define CH_TX_ON       BIT(0)
#define CH_RX_ON       BIT(1)
#define CH_CPHA        BIT(2)
#define CH_CPOL        BIT(3)
#define CH_SW_RST      BIT(5)
#define MODE_TRAIL_MAX (0x3ffu << 19)
#define SEL_INACTIVE   BIT(0)
#define SEL_AUTO       (BIT(1) | 2u << 4)
#define PENDING_ALL    0x1fu
#define PACKET_ON      BIT(16)
#define TX_LEVEL(st)   ((st) >> 6 & 0x1ffu)
#define RX_LEVEL(st)   ((st) >> 15 & 0x1ffu)

#define CMU_SRC_PERIL1      (CMU_BASE + 0xc254u)
#define CMU_SRC_MASK_PERIL1 (CMU_BASE + 0xc354u)
#define CMU_DIV_PERIL1      (CMU_BASE + 0xc554u)
#define CMU_DIV_STAT_PERIL1 (CMU_BASE + 0xc654u)
#define CMU_GATE_SCLK_PERIL (CMU_BASE + 0xc850u)
#define GATE_SCLK_SPI0      BIT(6)
#define SEL_MPLL_PRE        6u

#define CHUNK      64u
#define TIMEOUT_US 10000

static bool up;
static uint32_t ch_mode;

static uint32_t rd(uint32_t reg)
{
	return readl(SPI_BASE(0) + reg);
}

static void wr(uint32_t reg, uint32_t v)
{
	writel(v, SPI_BASE(0) + reg);
}

/* The FIFOs take and give a byte per 8-bit access. */
static volatile uint8_t *fifo(uint32_t reg)
{
	return (volatile uint8_t *)(uintptr_t)(SPI_BASE(0) + reg);
}

static void gates(bool on)
{
	uint32_t flags = irq_save();
	uint32_t ip = readl(CMU_GATE_IP_PERIL), sclk = readl(CMU_GATE_SCLK_PERIL);
	writel(on ? ip | GATE_SPI(0) : ip & ~GATE_SPI(0), CMU_GATE_IP_PERIL);
	writel(on ? sclk | GATE_SCLK_SPI0 : sclk & ~GATE_SCLK_SPI0, CMU_GATE_SCLK_PERIL);
	irq_restore(flags);
}

static uint32_t sclk_setup(uint32_t hz)
{
	uint32_t ratio, pre, got;
	if (!spi_clk_div(cmu_mpll_pre_hz(), hz, &ratio, &pre, &got))
		return 0;
	uint32_t flags = irq_save();
	writel((readl(CMU_SRC_PERIL1) & ~(0xfu << 16)) | SEL_MPLL_PRE << 16, CMU_SRC_PERIL1);
	writel(readl(CMU_SRC_MASK_PERIL1) | BIT(16), CMU_SRC_MASK_PERIL1);
	writel((readl(CMU_DIV_PERIL1) & ~0xff0fu) | pre << 8 | ratio, CMU_DIV_PERIL1);
	irq_restore(flags);
	uint32_t t0 = time_us();
	while (readl(CMU_DIV_STAT_PERIL1) & 0x101u)
		if (time_us() - t0 > 1000) {
			log_printf("spi0: sclk dividers still changing, stat %08lx\n",
				   readl(CMU_DIV_STAT_PERIL1));
			break;
		}
	return got;
}

static void flush(void)
{
	wr(PACKET_CNT, 0);
	wr(CH_CFG, ch_mode | CH_SW_RST);
	for (unsigned k = 0; k < 512 && (TX_LEVEL(rd(STATUS)) || RX_LEVEL(rd(STATUS))); k++)
		(void)*fifo(RX_DATA);
	wr(CH_CFG, ch_mode);
}

static void setup(void)
{
	gates(true);
	wr(SLAVE_SEL, SEL_INACTIVE);
	wr(INT_EN, 0);
	wr(MODE_CFG, MODE_TRAIL_MAX);
	wr(PENDING_CLR, PENDING_ALL);
	wr(SWAP_CFG, 0);
	wr(FB_CLK, 0);
	flush();
	gates(false);
}

void spi_resume(void)
{
	if (up)
		setup();
}

int spi_init(unsigned port, const uint8_t pins[3], unsigned func, unsigned mode, uint32_t hz)
{
	if (port || mode > 3)
		return -1;
	gpio_config(pins[0], func, GPIO_OUTPUT, GPIO_PULL_NONE, 8);
	gpio_config(pins[1], func, GPIO_INPUT, GPIO_PULL_DOWN, 8);
	gpio_config(pins[2], func, GPIO_OUTPUT, GPIO_PULL_UP, 8);
	gates(false);
	uint32_t got = sclk_setup(hz);
	if (!got) {
		log_printf("spi0: no divider for %lu Hz\n", hz);
		return -1;
	}
	ch_mode = (mode & 1 ? CH_CPHA : 0) | (mode & 2 ? CH_CPOL : 0);
	setup();
	up = true;
	log_printf("spi0: mode %u at %lu Hz\n", mode, got);
	return 0;
}

static int chunk(const uint8_t *tx, uint8_t *rx, unsigned n)
{
	flush();
	wr(PACKET_CNT, PACKET_ON | n);
	for (unsigned i = 0; tx && i < n; i++)
		*fifo(TX_DATA) = tx[i];
	wr(CH_CFG, ch_mode | CH_RX_ON | (tx ? CH_TX_ON : 0));
	uint32_t t0 = time_us();
	while (RX_LEVEL(rd(STATUS)) < n)
		if (time_us() - t0 > TIMEOUT_US) {
			log_printf("spi0: timeout, status %08lx\n", rd(STATUS));
			return -1;
		}
	for (unsigned i = 0; i < n; i++) {
		uint8_t v = *fifo(RX_DATA);
		if (rx)
			rx[i] = v;
	}
	return 0;
}

int spi_xfer(unsigned port, const uint8_t *tx, uint8_t *rx, unsigned n)
{
	if (port || !up)
		return -1;
	int ret = 0;
	gates(true);
	wr(SLAVE_SEL, SEL_AUTO);
	for (unsigned i = 0, k; i < n && !ret; i += k) {
		k = n - i < CHUNK ? n - i : CHUNK;
		ret = chunk(tx ? tx + i : NULL, rx ? rx + i : NULL, k);
	}
	flush();
	wr(SLAVE_SEL, SEL_INACTIVE);
	gates(false);
	return ret;
}
