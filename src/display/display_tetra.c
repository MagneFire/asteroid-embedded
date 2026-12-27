/* The SmartWatch 3's display: a transflective NT35310 LCD of 320 x 320 on
 * one lane of DSI0, in command mode. The panel keeps the picture in a
 * memory of its own, so a frame only goes out when there is a new one:
 * AXIPV fetches it from the frame buffer and feeds the DSI block's pixel
 * FIFO, whose two packet engines wrap it in one long write per line.
 * Both are polled, in u-boot's order and with its values.
 *
 * u-boot leaves the link up and the panel lit with its logo, and that is
 * taken over: the link's PLL, PHY and timing are kept as found, also for
 * bringing the link back after it was down, and the panel only gets the
 * vendor's settings, which u-boot's table has part of. Without u-boot's
 * link there is no display.
 *
 * The always-on face is the panel's idle mode, eight colours read by
 * daylight with the backlight off. Between its frames and with the screen
 * off the link is down as the vendor's kernel takes it down: the lanes in
 * their ultra low power state, the PHY, its LDO and the PLL off and the
 * clocks gated. The panel sleeps with the screen off; with
 * display_panel_kept off it is held in reset instead, as the vendor does,
 * and started from reset again. */
#include <string.h>
#include "asteroid.h"
#include "display.h"

#define WIDTH  320
#define HEIGHT 320
#define RESET  (board->panel.reset_gpio)

#define DSI_CTRL       (DSI0_BASE + 0x00)
#define DSI_TXPKT1_C   (DSI0_BASE + 0x04)
#define DSI_TXPKT1_H   (DSI0_BASE + 0x08)
#define DSI_TXPKT2_C   (DSI0_BASE + 0x0c)
#define DSI_TXPKT2_H   (DSI0_BASE + 0x10)
#define DSI_CMD_FIFO   (DSI0_BASE + 0x1c)
#define DSI_PIXEL_FIFO (DSI0_BASE + 0x20)
#define DSI_DISP1_CTRL (DSI0_BASE + 0x2c)
#define DSI_INT_STAT   (DSI0_BASE + 0x30)
#define DSI_INT_EN     (DSI0_BASE + 0x34)
#define DSI_STAT       (DSI0_BASE + 0x38)
#define DSI_PHYC       (DSI0_BASE + 0x4c)
#define DSI_TIMEOUTS   (DSI0_BASE + 0x3c)
#define DSI_TIMING     (DSI0_BASE + 0x50)
#define DSI_PHY_AFEC0  (DSI0_BASE + 0x70)
#define TIMEOUT_REGS   4
#define TIMING_REGS    8

#define CTRL_EN            BIT(0)
#define CTRL_CLEAR_FIFOS   0xf0u
#define TXPKT_EN           BIT(0)
#define TXPKT_LONG         BIT(2)
#define TXPKT_LP           BIT(3)
#define TXPKT_PIXEL_FIFO   (2u << 8)
#define TXPKT_REPEAT(n)    ((uint32_t)(n) << 10)
#define HEADER_LENGTH(n)   ((uint32_t)(n) << 8)
#define HEADER_CMD_FIFO(n) ((uint32_t)(n) << 24)
#define DISP1_EN           BIT(0)
#define DISP1_FORMAT(n)    ((n) << 1)
#define DISP1_FORMAT_MASK  DISP1_FORMAT(3u)
#define DISP1_THRESH(n)    ((n) << 4)
#define FORMAT_888         1u
#define FORMAT_BYTES       3u
#define FRAME_THRESH       8u
#define COMMAND_THRESH     192u
#define STAT_ALL           0xffffffffu
#define INT_ALL            0x7fffffffu
#define STAT_TXPKT1_DONE   BIT(1)
#define STAT_CLOCK_STOP    BIT(16)
#define STAT_CLOCK_ULPS    BIT(18)
#define STAT_D0_STOP       BIT(24)
#define STAT_D0_ULPS       BIT(25)
#define PHYC_D0_ULPS       BIT(1)
#define PHYC_D0_FORCE_STOP BIT(2)
#define PHYC_CLOCK_ULPS    BIT(17)
#define AFEC0_PD_BG        BIT(11)
#define AFEC0_PD           BIT(12)
#define AFEC0_RESET        BIT(13)

#define DT_DCS_WRITE       0x05u
#define DT_DCS_WRITE_PARAM 0x15u
#define DT_DCS_LONG        0x39u
/* A long write of up to this many bytes fits the command FIFO; a longer
 * one sends all but the bytes over a multiple of 4 through the pixel
 * FIFO. */
#define CMD_FIFO_MAX 15
#define PACKET_MAX   64

#define AXIPV_NEXT_ADDR    (AXIPV_BASE + 0x00)
#define AXIPV_LINE_STRIDE  (AXIPV_BASE + 0x0c)
#define AXIPV_LINE_BYTES   (AXIPV_BASE + 0x10)
#define AXIPV_LINES        (AXIPV_BASE + 0x14)
#define AXIPV_BURST_LEN    (AXIPV_BASE + 0x18)
#define AXIPV_WATER_1      (AXIPV_BASE + 0x1c)
#define AXIPV_WATER_2      (AXIPV_BASE + 0x20)
#define AXIPV_START_THRESH (AXIPV_BASE + 0x24)
#define AXIPV_TE_LINE      (AXIPV_BASE + 0x28)
#define AXIPV_CTRL         (AXIPV_BASE + 0x2c)
#define AXIPV_INTR_EN      (AXIPV_BASE + 0x34)
#define AXIPV_INTR_STAT    (AXIPV_BASE + 0x38)
#define AXIPV_INTR_CLR     (AXIPV_BASE + 0x3c)
#define AXIPV_ID_CFG_1     (AXIPV_BASE + 0x40)
#define AXIPV_ID_CFG_2     (AXIPV_BASE + 0x44)
#define AXIPV_EMPTY_THRESH (AXIPV_BASE + 0x48)

#define AXIPV_EN        BIT(0)
#define AXIPV_RESETN    BIT(1)
#define AXIPV_ACTIVE    BIT(4)
#define AXIPV_FORMAT(n) ((n) << 5)
/* The pixel FIFO is AXIPV's while these are set, and no long command can
 * use it. */
#define AXIPV_OWNS_FIFO (BIT(8) | BIT(29))
/* u-boot's for one frame in command mode: out of reset, single shot, 8
 * transfers outstanding, with the pixel FIFO. */
#define AXIPV_ONE_FRAME   0x20012f0eu
#define AXIPV_INT_START   BIT(7)
#define AXIPV_BURST       7u
#define AXIPV_ID_2        0x80u
#define AXIPV_FIRST_BYTES 1792u
#define AXIPV_NEXT_BYTES  96u
/* The frame buffer's words are 0x00rrggbb; format 0 matches the NT35310
 * panel's RGB channel order (u-boot uses format 1 for 0x00bbggrr). */
#define AXIPV_PIXELS 0u

#define MM_DSI0_AXI_GATE (MM_CCU_BASE + 0x280)
#define MM_DSI0_ESC_GATE (MM_CCU_BASE + 0x284)
#define MM_AXIPV_GATE    (MM_CCU_BASE + 0x29c)
#define MM_DSI0_DIV      (MM_CCU_BASE + 0xa1c)
#define MM_PLLDSIA       (MM_CCU_BASE + 0xc00)
#define MM_PLLDSIC       (MM_CCU_BASE + 0xc08)
#define MM_SOFT_RSTN1    (MM_RST_BASE + 0x08)
#define MM_DSI0_LDO      (MM_CFG_BASE + 0x30)
#define GATE_EN          BIT(0)
#define GATE_RUNNING     BIT(16)
#define DIV_PIXEL_PLL    0xfu
#define PLL_RESETB       BIT(0)
#define PLL_POST_RESETB  BIT(1)
#define PLL_PWRDWN       BIT(3)
#define PLL_LOCK         BIT(28)
#define PLL_OUT_OFF      BIT(9)
#define PLL_LOAD         BIT(11)
#define RSTN1_DSI0       BIT(1)
#define LDO_ON           0x00000005u
#define LDO_OFF          0x00800004u

#define DCS_SLEEP_IN        0x10
#define DCS_SLEEP_OUT       0x11
#define DCS_NORMAL_MODE     0x13
#define DCS_DISPLAY_OFF     0x28
#define DCS_DISPLAY_ON      0x29
#define DCS_MEMORY_START    0x2c
#define DCS_MEMORY_CONTINUE 0x3c

#define SLEEP_OUT_MS      96
#define SLEEP_IN_MS       64
#define DISPLAY_SWITCH_MS 16
#define RESET_HIGH_MS     2
#define RESET_MS          11
#define PHY_RESET_MS      2
#define LDO_MS            1
#define LANES_STOP_US     100
#define LANES_TIMEOUT_US  10000
#define PACKET_TIMEOUT_US 10000
#define PACKET_TRIES      3
#define FETCH_TIMEOUT_US  2000
#define FRAME_TIMEOUT_US  100000
#define CLOCK_TIMEOUT_US  5000
#define MISSES_MAX        3

#define GAMMA(a, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p, q, r) \
	{ a, 0, b, 0, c, 0, d, 0, e, 0, f, 0, g, 0, h, 0, i, 0,     \
	  j, 0, k, 0, l, 0, m, 0, n, 0, o, 0, p, 0, q, 0, r, 0 }
#define OFFSETS(a, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p) \
	{ a, 0, b, 0, c, 0, d, 0, e, 0, f, 0, g, 0, h, 0,       \
	  i, 0, j, 0, k, 0, l, 0, m, 0, n, 0, o, 0, p, 0 }

/* The vendor's settings for the panel out of sleep: inversion, then the
 * brightness control with its thresholds, the gamma curves of red, green
 * and blue and the offsets to them, and the brightness control on. */
/* clang-format off */
static const struct dcs_step settings[] = {
	{ 0xed, 2, 0, { 0x01, 0xfe } },
	{ 0xbf, 1, 0, { 0xaa } },
	{ 0xb4, 1, 0, { 0x0d } },
	{ 0xef, 1, 0, { 0xaa } },
	{ 0x51, 1, 0, { 0xff } },
	{ 0x53, 1, 0, { 0x2c } },
	{ 0xed, 2, 0, { 0x01, 0xfe } },
	{ 0xdf, 1, 0, { 0x10 } },
	{ 0xbf, 1, 0, { 0xaa } },
	{ 0xba, 4, 0, { 0x24, 0x00, 0x00, 0x00 } },
	{ 0xc1, 6, 0, { 0x20, 0x00, 0x01, 0x00, 0xff, 0x00 } },
	{ 0xc4, 26, 0, { 0x62, 0, 0x05, 0, 0x84, 0, 0xf0, 0, 0x18, 0, 0xa4, 0, 0x12, 0,
			 0x50, 0, 0x0c, 0, 0x17, 0, 0x95, 0, 0xf3, 0, 0xe6, 0 } },
	{ 0xe9, 4, 0, { 0xaa, 0x00, 0x00, 0x00 } },
	{ 0xe0, 36, 0, GAMMA(0x03, 0x11, 0x19, 0x25, 0x2b, 0x31, 0x3c, 0x4d, 0x5a,
			     0x65, 0x6f, 0x7a, 0x88, 0x8f, 0x9c, 0xaa, 0xbb, 0xf8) },
	{ 0xe1, 36, 0, GAMMA(0x04, 0x10, 0x18, 0x24, 0x33, 0x3a, 0x45, 0x57, 0x63,
			     0x6f, 0x7a, 0x87, 0x8c, 0x98, 0x9f, 0xac, 0xc7, 0xfa) },
	{ 0xe2, 36, 0, GAMMA(0x03, 0x1a, 0x24, 0x30, 0x35, 0x3c, 0x47, 0x56, 0x64,
			     0x70, 0x7c, 0x87, 0x92, 0x99, 0xa8, 0xb4, 0xce, 0xf8) },
	{ 0xe3, 36, 0, GAMMA(0x04, 0x1c, 0x25, 0x30, 0x3f, 0x46, 0x51, 0x62, 0x6e,
			     0x7a, 0x85, 0x92, 0x99, 0xa3, 0xaa, 0xb6, 0xd0, 0xfa) },
	{ 0xe4, 36, 0, GAMMA(0x03, 0x22, 0x2d, 0x38, 0x40, 0x45, 0x50, 0x64, 0x6d,
			     0x79, 0x83, 0x8f, 0x9c, 0xa1, 0xb1, 0xbd, 0xd9, 0xf8) },
	{ 0xe5, 36, 0, GAMMA(0x04, 0x23, 0x2b, 0x37, 0x47, 0x4e, 0x59, 0x64, 0x76,
			     0x82, 0x8e, 0x99, 0xa0, 0xac, 0xa2, 0xbf, 0xda, 0xfa) },
	{ 0xe6, 32, 0, OFFSETS(0x22, 0x22, 0x62, 0x44, 0x44, 0x64, 0x67, 0x76,
			       0x77, 0x54, 0x25, 0x56, 0x35, 0x77, 0xbb, 0xcc) },
	{ 0xe7, 32, 0, OFFSETS(0x22, 0x13, 0x61, 0x44, 0x34, 0x65, 0x56, 0x66,
			       0x79, 0x54, 0x25, 0x46, 0x46, 0x77, 0xbb, 0xcc) },
	{ 0xe8, 32, 0, OFFSETS(0x22, 0x22, 0x62, 0x43, 0x44, 0x55, 0x56, 0x87,
			       0x76, 0x55, 0x26, 0x56, 0x45, 0x87, 0xbb, 0xcc) },
	{ 0xef, 1, 0, { 0xaa } },
	{ 0x55, 1, 0, { 0x03 } },
};

/* Brightness control off, the 320 lines as the partial area, idle mode
 * and its refresh rate. */
static const struct dcs_step idle_on[] = {
	{ 0x55, 1, 0, { 0x00 } },
	{ 0x12, 0, 0, { 0 } },
	{ 0x30, 4, 0, { 0x00, 0x00, 0x01, 0x3f } },
	{ 0x39, 0, 0, { 0 } },
	{ 0xed, 2, 0, { 0x01, 0xfe } },
	{ 0xb0, 1, 0, { 0x03 } },
	{ 0xb2, 3, 0, { 0x8d, 0xeb, 0x8d } },
};
static const struct dcs_step idle_off[] = {
	{ 0x38, 0, 0, { 0 } },
	{ DCS_NORMAL_MODE, 0, 0, { 0 } },
	{ 0x55, 1, 0, { 0x03 } },
};
static const struct dcs_step sleep_in[] = {
	{ DCS_DISPLAY_OFF, 0, DISPLAY_SWITCH_MS, { 0 } },
	{ DCS_SLEEP_IN, 0, 0, { 0 } },
};
/* clang-format on */

/* What is logged of the bootloader's state: the DSI block without its
 * FIFOs, AXIPV, the multimedia clocks' policies, gates, dividers and DSI
 * PLL, the PHY's LDO, the tearing signal's input and the pads of that
 * signal, the panel's reset and the backlight's enable. */
static const struct {
	const char *name;
	uint32_t base;
	uint16_t from, to;
} dumped[] = {
	{ "dsi", DSI0_BASE, 0x00, 0x18 },    { "dsi", DSI0_BASE, 0x28, 0x70 },
	{ "axipv", AXIPV_BASE, 0x00, 0x48 }, { "mm", MM_CCU_BASE, 0x008, 0x01c },
	{ "mm", MM_CCU_BASE, 0x280, 0x284 }, { "mm", MM_CCU_BASE, 0x29c, 0x29c },
	{ "mm", MM_CCU_BASE, 0xa00, 0xa00 }, { "mm", MM_CCU_BASE, 0xa1c, 0xa1c },
	{ "mm", MM_CCU_BASE, 0xc00, 0xc14 }, { "mm", MM_CCU_BASE, 0xc24, 0xc24 },
	{ "mm", MM_CCU_BASE, 0xc2c, 0xc2c }, { "cfg", MM_CFG_BASE, 0x30, 0x30 },
	{ "te", MM_TECTL_BASE, 0x08, 0x08 }, { "te", MM_TECTL_BASE, 0x18, 0x18 },
	{ "pad", PADCTRL_BASE, 0x38, 0x38 }, { "pad", PADCTRL_BASE, 0x44, 0x44 },
	{ "pad", PADCTRL_BASE, 0x9c, 0x9c },
};

struct fb fb;
bool display_panel_kept = true;
static bool started, panel_asleep, reset_held, idle, resting, kicked, low_power = true;
static unsigned misses;
static uint32_t frames, waits, timeouts, sleep_in_t;
static uint32_t kept_ctrl, kept_phyc, kept_afec0, kept_div, kept_timing[TIMING_REGS];
static uint8_t backlight_level = 255, backlight_code;
static void (*idle_hook)(void);

void display_set_idle_hook(void (*fn)(void))
{
	idle_hook = fn;
}

uint32_t display_timeouts(void)
{
	return timeouts;
}

uint32_t display_frames(void)
{
	return frames;
}

uint32_t display_waits(void)
{
	return waits;
}

uint32_t *display_backbuffer(void)
{
	return fb.buf[fb.back];
}

static bool mm_gates_running(void)
{
	return (readl(MM_DSI0_AXI_GATE) & GATE_RUNNING) && (readl(MM_AXIPV_GATE) & GATE_RUNNING);
}

static bool dsi_link_live(void)
{
	return mm_gates_running() && (readl(DSI_CTRL) & CTRL_EN) && (readl(DSI_PHYC) & BIT(0));
}

void display_splash_size(uint32_t *w, uint32_t *h)
{
	*w = *h = (started || bcm_boot_panel_lit() || dsi_link_live()) ? WIDTH : 0;
}

static void snapshot(bool mm_live)
{
	for (unsigned i = 0; i < ARRAY_SIZE(dumped); i++) {
		if (!mm_live && (dumped[i].base == DSI0_BASE || dumped[i].base == AXIPV_BASE))
			continue;
		for (uint32_t off = dumped[i].from; off <= dumped[i].to; off += 16) {
			char line[48];
			int n = 0;
			for (uint32_t o = off; o <= dumped[i].to && o < off + 16; o += 4)
				n += snprintf(line + n, sizeof line - (size_t)n, " %08lx",
					      readl(dumped[i].base + o));
			log_printf("display: %s %03lx:%s\n", dumped[i].name, off, line);
		}
	}
}

static bool stat_wait(uint32_t bits, uint32_t timeout_us)
{
	uint32_t t0 = time_us();
	while ((readl(DSI_STAT) & bits) != bits)
		if (time_us() - t0 > timeout_us)
			return false;
	return true;
}

static void wait_fed(uint32_t ms)
{
	uint32_t t0 = time_ms();
	while (time_ms() - t0 < ms)
		wdt_feed();
}

/* Before each packet, once the lanes are back in their stop state. */
static void fifos_clear(void)
{
	stat_wait(STAT_CLOCK_STOP | STAT_D0_STOP, LANES_STOP_US);
	writel(readl(DSI_CTRL) | CTRL_CLEAR_FIFOS, DSI_CTRL);
	delay_us(10);
}

/* One DCS write on the first packet engine, d[0] the command. */
static int packet(const uint8_t *d, unsigned n)
{
	uint32_t header, ctrl = TXPKT_REPEAT(1) | TXPKT_EN | (low_power ? TXPKT_LP : 0);
	writel(STAT_ALL, DSI_STAT);
	writel(INT_ALL, DSI_INT_STAT);
	writel(readl(DSI_DISP1_CTRL) | DISP1_EN, DSI_DISP1_CTRL);
	fifos_clear();
	if (n <= 2) {
		header = n == 2 ? DT_DCS_WRITE_PARAM | (uint32_t)d[1] << 16 : DT_DCS_WRITE;
		header |= (uint32_t)d[0] << 8;
	} else {
		unsigned head = n <= CMD_FIFO_MAX ? n : n & 3;
		for (unsigned i = 0; i < head; i++)
			writel(d[i], DSI_CMD_FIFO);
		if (head < n) {
			writel((readl(DSI_DISP1_CTRL) & ~DISP1_FORMAT_MASK) |
				       DISP1_FORMAT(FORMAT_BYTES) | DISP1_EN,
			       DSI_DISP1_CTRL);
			for (unsigned i = head; i < n; i += 4)
				writel((uint32_t)d[i] << 24 | (uint32_t)d[i + 1] << 16 |
					       (uint32_t)d[i + 2] << 8 | d[i + 3],
				       DSI_PIXEL_FIFO);
			ctrl |= TXPKT_PIXEL_FIFO;
		}
		header = DT_DCS_LONG | HEADER_LENGTH(n) | HEADER_CMD_FIFO(head);
		ctrl |= TXPKT_LONG;
	}
	writel(header, DSI_TXPKT1_H);
	delay_us(10);
	writel(ctrl, DSI_TXPKT1_C);
	bool sent = stat_wait(STAT_TXPKT1_DONE, PACKET_TIMEOUT_US);
	for (unsigned attempt = 1; !sent && attempt < PACKET_TRIES; attempt++) {
		writel(ctrl & ~TXPKT_EN, DSI_TXPKT1_C);
		delay_us(1);
		writel(ctrl, DSI_TXPKT1_C);
		sent = stat_wait(STAT_TXPKT1_DONE, PACKET_TIMEOUT_US);
	}
	uint32_t stat = readl(DSI_STAT);
	writel(ctrl & ~TXPKT_EN, DSI_TXPKT1_C);
	writel(readl(DSI_DISP1_CTRL) & ~DISP1_EN, DSI_DISP1_CTRL);
	if (!sent) {
		log_printf("display: command %02x not sent, status %08lx\n", d[0], stat);
		return -1;
	}
	return 0;
}

static int command(uint8_t cmd, const uint8_t *params, unsigned n)
{
	uint8_t d[PACKET_MAX];
	if (n + 1 > sizeof d)
		return -1;
	d[0] = cmd;
	if (n)
		memcpy(d + 1, params, n);
	return packet(d, n + 1);
}

static int run(const struct dcs_step *s, unsigned n)
{
	int ret = 0;
	for (unsigned i = 0; i < n; i++) {
		ret |= command(s[i].cmd, s[i].data, s[i].len);
		if (s[i].delay_ms)
			delay_ms(s[i].delay_ms);
	}
	return ret;
}

static void axipv_reset(void)
{
	writel(0, AXIPV_CTRL);
	for (unsigned i = 0; i < 10 && !(readl(AXIPV_CTRL) & AXIPV_RESETN); i++)
		delay_us(5);
}

/* AXIPV stopped and the pixel FIFO back with the DSI block, both packet
 * engines disarmed. */
static void release(void)
{
	writel(readl(AXIPV_CTRL) & ~AXIPV_EN, AXIPV_CTRL);
	for (unsigned i = 0; i < 10 && (readl(AXIPV_CTRL) & AXIPV_ACTIVE); i++)
		delay_us(100);
	if (readl(AXIPV_CTRL) & AXIPV_ACTIVE)
		axipv_reset();
	writel(readl(AXIPV_CTRL) & ~AXIPV_OWNS_FIFO, AXIPV_CTRL);
	writel(readl(DSI_TXPKT1_C) & ~TXPKT_EN, DSI_TXPKT1_C);
	writel(readl(DSI_TXPKT2_C) & ~TXPKT_EN, DSI_TXPKT2_C);
	writel(readl(DSI_DISP1_CTRL) & ~DISP1_EN, DSI_DISP1_CTRL);
}

/* The frame starts on the second engine with one line and goes on with
 * the other lines on the first, which is the one that reports the end.
 * Each line is a long write of the command from the command FIFO and
 * its pixels from the pixel FIFO. */
static bool push(const uint32_t *buf)
{
	uint32_t header = DT_DCS_LONG | HEADER_LENGTH(WIDTH * 3 + 1) | HEADER_CMD_FIFO(1),
		 line = TXPKT_PIXEL_FIFO | TXPKT_LONG | TXPKT_EN,
		 ctrl = AXIPV_ONE_FRAME | AXIPV_FORMAT(AXIPV_PIXELS);
	writel(STAT_ALL, DSI_STAT);
	writel(INT_ALL, DSI_INT_STAT);
	writel(DISP1_THRESH(FRAME_THRESH) | DISP1_FORMAT(FORMAT_888) | DISP1_EN, DSI_DISP1_CTRL);
	fifos_clear();
	writel(DCS_MEMORY_START, DSI_CMD_FIFO);
	writel(DCS_MEMORY_CONTINUE, DSI_CMD_FIFO);
	writel(header, DSI_TXPKT2_H);
	delay_us(10);
	writel(line | TXPKT_REPEAT(1), DSI_TXPKT2_C);
	writel(header, DSI_TXPKT1_H);
	delay_us(10);
	writel(line | TXPKT_REPEAT(HEIGHT - 1), DSI_TXPKT1_C);

	writel(dma_addr(buf), AXIPV_NEXT_ADDR);
	writel(WIDTH * 4, AXIPV_LINE_BYTES);
	writel(HEIGHT, AXIPV_LINES);
	writel(WIDTH * 4, AXIPV_LINE_STRIDE);
	writel(AXIPV_BURST, AXIPV_BURST_LEN);
	writel(HEIGHT - 1, AXIPV_TE_LINE);
	writel(0, AXIPV_INTR_EN);
	writel(0xffffffff, AXIPV_INTR_CLR);
	writel(0, AXIPV_ID_CFG_1);
	writel(AXIPV_ID_2, AXIPV_ID_CFG_2);
	writel(AXIPV_FIRST_BYTES, AXIPV_START_THRESH);
	writel(AXIPV_FIRST_BYTES + 1, AXIPV_WATER_1);
	writel(AXIPV_FIRST_BYTES / 4, AXIPV_WATER_2);
	writel(0, AXIPV_EMPTY_THRESH);
	writel(ctrl, AXIPV_CTRL);
	writel(ctrl | AXIPV_EN, AXIPV_CTRL);
	uint32_t t0 = time_us();
	while (!(readl(AXIPV_INTR_STAT) & AXIPV_INT_START))
		if (time_us() - t0 > FETCH_TIMEOUT_US)
			return false;
	delay_us(1);
	writel(AXIPV_NEXT_BYTES, AXIPV_START_THRESH);
	return true;
}

static bool gate(uint32_t reg, bool on)
{
	uint32_t v = readl(reg), t0 = time_us();
	writel(on ? v | GATE_EN : v & ~GATE_EN, reg);
	while (!!(readl(reg) & GATE_RUNNING) != on)
		if (time_us() - t0 > CLOCK_TIMEOUT_US) {
			log_printf("display: clock %03lx stuck %s\n", reg - MM_CCU_BASE,
				   on ? "off" : "on");
			return false;
		}
	return true;
}

/* The DSI block as u-boot had it: the PHY's LDO, the PHY through its
 * reset, the controller, the lanes and their timing, no timeouts. */
static bool dsi_start(void)
{
	writel(LDO_ON, MM_DSI0_LDO);
	delay_ms(LDO_MS);
	writel(kept_afec0 | AFEC0_RESET, DSI_PHY_AFEC0);
	delay_ms(PHY_RESET_MS);
	writel(kept_afec0, DSI_PHY_AFEC0);
	writel(STAT_ALL, DSI_STAT);
	writel(kept_ctrl, DSI_CTRL);
	writel(kept_phyc, DSI_PHYC);
	for (unsigned i = 0; i < TIMING_REGS; i++)
		writel(kept_timing[i], DSI_TIMING + 4 * i);
	for (unsigned i = 0; i < TIMEOUT_REGS; i++)
		writel(0, DSI_TIMEOUTS + 4 * i);
	writel(DISP1_THRESH(COMMAND_THRESH), DSI_DISP1_CTRL);
	writel(0, DSI_INT_EN);
	writel(readl(DSI_CTRL) | CTRL_CLEAR_FIFOS, DSI_CTRL);
	if (!stat_wait(STAT_D0_STOP, LANES_TIMEOUT_US)) {
		log_printf("display: lane not in its stop state, status %08lx\n", readl(DSI_STAT));
		return false;
	}
	return true;
}

static void link_clocks_off(void)
{
	ccu_unlock(MM_CCU_BASE);
	writel(readl(MM_DSI0_DIV) & ~DIV_PIXEL_PLL, MM_DSI0_DIV);
	writel(readl(MM_PLLDSIC) | PLL_OUT_OFF, MM_PLLDSIC);
	writel(readl(MM_PLLDSIA) | PLL_PWRDWN, MM_PLLDSIA);
	gate(MM_AXIPV_GATE, false);
	gate(MM_DSI0_ESC_GATE, false);
	gate(MM_DSI0_AXI_GATE, false);
	ccu_lock(MM_CCU_BASE);
}

static void link_down(void)
{
	writel(STAT_ALL, DSI_STAT);
	writel(readl(DSI_PHYC) | PHYC_CLOCK_ULPS | PHYC_D0_ULPS, DSI_PHYC);
	if (!stat_wait(STAT_CLOCK_ULPS | STAT_D0_ULPS, LANES_TIMEOUT_US))
		log_printf("display: lanes not in ULPS, status %08lx\n", readl(DSI_STAT));
	writel(0, DSI_PHYC);
	writel(readl(DSI_CTRL) & ~CTRL_EN, DSI_CTRL);
	writel(readl(DSI_PHY_AFEC0) | AFEC0_PD | AFEC0_PD_BG, DSI_PHY_AFEC0);
	writel(LDO_OFF, MM_DSI0_LDO);
	delay_ms(LDO_MS);
	link_clocks_off();
	pwrmgr_set_mm_active(false);
}

static bool link_up(void)
{
	if (!pwrmgr_set_mm_active(true))
		return false;
	ccu_unlock(MM_CCU_BASE);
	bool ok = gate(MM_DSI0_AXI_GATE, true);
	if (ok) {
		writel(readl(MM_PLLDSIA) & ~PLL_PWRDWN, MM_PLLDSIA);
		writel(readl(MM_PLLDSIA) | PLL_POST_RESETB, MM_PLLDSIA);
		writel(readl(MM_PLLDSIA) | PLL_POST_RESETB | PLL_RESETB, MM_PLLDSIA);
		uint32_t t0 = time_us();
		while (!(readl(MM_PLLDSIA) & PLL_LOCK))
			if (time_us() - t0 > CLOCK_TIMEOUT_US) {
				log_printf("display: DSI PLL not locked, %08lx\n",
					   readl(MM_PLLDSIA));
				ok = false;
				break;
			}
	}
	if (ok) {
		writel(readl(MM_PLLDSIC) & ~PLL_LOAD, MM_PLLDSIC);
		writel(readl(MM_PLLDSIC) | PLL_LOAD, MM_PLLDSIC);
		writel(readl(MM_PLLDSIC) & ~PLL_OUT_OFF, MM_PLLDSIC);
		writel(kept_div, MM_DSI0_DIV);
		ok = gate(MM_DSI0_ESC_GATE, true) && gate(MM_AXIPV_GATE, true);
	}
	ccu_lock(MM_CCU_BASE);
	if (!ok || !dsi_start()) {
		writel(LDO_OFF, MM_DSI0_LDO);
		link_clocks_off();
		pwrmgr_set_mm_active(false);
		return false;
	}
	return true;
}

/* The panel from reset to out of sleep with the vendor's settings and
 * the picture it showed last, its display still off. */
static int panel_start(void)
{
	bool was_idle = idle;
	if (!RESET) {
		log_printf("display: no reset line for the panel\n");
		return -1;
	}
	gpio_set(RESET, 1);
	delay_ms(RESET_HIGH_MS);
	gpio_set(RESET, 0);
	delay_ms(RESET_MS);
	gpio_set(RESET, 1);
	delay_ms(RESET_MS);
	reset_held = idle = false;
	int ret = command(DCS_SLEEP_OUT, NULL, 0);
	wait_fed(SLEEP_OUT_MS);
	ret |= run(settings, ARRAY_SIZE(settings));
	if (push(fb.buf[fb.back ^ 1]))
		stat_wait(STAT_TXPKT1_DONE, FRAME_TIMEOUT_US);
	release();
	if (was_idle) {
		ret |= run(idle_on, ARRAY_SIZE(idle_on));
		idle = true;
	}
	return ret;
}

/* The DSI block through its reset and the panel through its own. */
static bool recover(void)
{
	log_printf("display: starting the link and the panel again\n");
	axipv_reset();
	rst_pulse(MM_RST_BASE, 0x08, RSTN1_DSI0, 1);
	if (!dsi_start())
		return false;
	if (panel_start()) {
		log_printf("display: panel not started\n");
		return false;
	}
	return true;
}

static void frame_failed(void)
{
	timeouts++;
	if (misses < MISSES_MAX)
		log_printf("display: frame not sent, dsi %08lx axipv %08lx %08lx\n",
			   readl(DSI_STAT), readl(AXIPV_CTRL), readl(AXIPV_INTR_STAT));
	release();
	axipv_reset();
	if (++misses < MISSES_MAX)
		return;
	misses = 0;
	if (recover() && !panel_asleep)
		command(DCS_DISPLAY_ON, NULL, 0);
}

static void frame_wait(void)
{
	if (!kicked)
		return;
	uint32_t t0 = time_us();
	bool sent;
	while (!(sent = readl(DSI_STAT) & STAT_TXPKT1_DONE)) {
		if (idle_hook && !in_irq())
			idle_hook();
		/* The hook waited for this frame itself. */
		if (!kicked)
			return;
		if (time_us() - t0 > FRAME_TIMEOUT_US)
			break;
	}
	waits += time_us() - t0;
	kicked = false;
	if (!sent) {
		frame_failed();
		return;
	}
	release();
	misses = 0;
}

bool display_init(void)
{
	fb.width = fb.stride = WIDTH;
	fb.height = fb.panel_height = HEIGHT;
	fb.buf[0] = (uint32_t *)(uintptr_t)FB_BASE;
	fb.buf[1] = (uint32_t *)(uintptr_t)(FB_BASE + WIDTH * HEIGHT * 4);
	fb.back = 0;
	memset(fb.buf[0], 0, WIDTH * HEIGHT * 8);
	dcache_clean_range(fb.buf[0], WIDTH * HEIGHT * 8);
	bool mm_live = mm_gates_running();
	snapshot(mm_live);
	if (!dsi_link_live()) {
		log_printf("display: no live bootloader link (%s), not started\n",
			   mm_live ? "dsi off" : "clocks off");
		return false;
	}
	kept_ctrl = readl(DSI_CTRL) & ~CTRL_CLEAR_FIFOS;
	kept_phyc = readl(DSI_PHYC) & ~(PHYC_CLOCK_ULPS | PHYC_D0_ULPS | PHYC_D0_FORCE_STOP);
	kept_afec0 = readl(DSI_PHY_AFEC0) & ~(AFEC0_RESET | AFEC0_PD | AFEC0_PD_BG);
	kept_div = readl(MM_DSI0_DIV);
	for (unsigned i = 0; i < TIMING_REGS; i++)
		kept_timing[i] = readl(DSI_TIMING + 4 * i);
	writel(0, DSI_INT_EN);
	release();
	if (RESET) {
		gpio_set(RESET, 1);
		gpio_config(RESET, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
		gpio_set(RESET, 1);
	}
	if (board->backlight && !board->backlight->init())
		log_printf("display: no backlight\n");
	started = true;
	if (command(DCS_NORMAL_MODE, NULL, 0) | run(settings, ARRAY_SIZE(settings)))
		log_printf("display: panel settings not all sent\n");
	log_printf("display: %ux%u, the bootloader's picture is kept\n", WIDTH, HEIGHT);
	return true;
}

bool display_rest(void)
{
	if (resting || !started)
		return true;
	frame_wait();
	link_down();
	resting = true;
	return true;
}

void display_active(void)
{
	if (!resting)
		return;
	if (link_up())
		resting = false;
}

static bool ensure_active(void)
{
	display_active();
	return !resting;
}

static void flip(bool touched)
{
	if (!started || panel_asleep || !ensure_active())
		return;
	uint32_t *buf = fb.buf[fb.back];
	if (touched)
		dcache_clean_range(buf, WIDTH * HEIGHT * 4);
	frame_wait();
	if (!push(buf)) {
		frame_failed();
		return;
	}
	kicked = true;
	frames++;
	fb.back ^= 1;
}

void display_flip(void)
{
	flip(true);
}

void display_flip_untouched(void)
{
	flip(false);
}

void display_wait_idle(void)
{
	frame_wait();
}

bool display_take_lost(void)
{
	return false;
}

void display_lend(void)
{
}

void display_reclaim(void)
{
}

void display_start_lent(void)
{
}

bool display_showing(void)
{
	return started && !panel_asleep;
}

uint8_t display_brightness(void)
{
	return backlight_level;
}

/* The backlight is dark with the panel asleep and in its idle mode, so
 * the level is kept for when it lights up again. */
static bool backlit(void)
{
	return board->backlight && !panel_asleep && !idle;
}

static void backlight_restore(void)
{
	if (!backlit())
		return;
	if (backlight_code)
		board->backlight->set_code(backlight_code);
	else
		board->backlight->set(backlight_level);
}

void display_set_brightness(uint8_t level)
{
	backlight_level = level;
	backlight_code = 0;
	backlight_restore();
}

void display_set_backlight_code(uint8_t code)
{
	backlight_code = code;
	if (backlit())
		board->backlight->set_code(code);
}

/* Idle mode: the panel shows its memory in eight colours at a lower
 * rate, for the always-on face, without the backlight. */
void display_set_idle(bool enabled)
{
	if (!started || panel_asleep || enabled == idle || !ensure_active())
		return;
	frame_wait();
	if (enabled) {
		if (board->backlight)
			board->backlight->set(0);
		run(idle_on, ARRAY_SIZE(idle_on));
		idle = true;
		return;
	}
	run(idle_off, ARRAY_SIZE(idle_off));
	idle = false;
	backlight_restore();
}

void display_sleep(void)
{
	if (board->backlight)
		board->backlight->set(0);
	backlight_code = 0;
	if (!started || panel_asleep || !ensure_active())
		return;
	frame_wait();
	if (idle)
		run(idle_off, ARRAY_SIZE(idle_off));
	idle = false;
	run(sleep_in, ARRAY_SIZE(sleep_in));
	sleep_in_t = time_ms();
	panel_asleep = true;
	if (!display_panel_kept && RESET) {
		wait_fed(SLEEP_IN_MS);
		gpio_set(RESET, 0);
		reset_held = true;
	}
}

/* Out of sleep with the picture still off, so a new frame can be drawn
 * before display_show puts it on screen. A sleep out that does not go
 * out starts the link and the panel again. */
void display_wake_hidden(void)
{
	if (!started || !panel_asleep || !ensure_active())
		return;
	panel_asleep = false;
	if (reset_held) {
		if (panel_start())
			recover();
		return;
	}
	uint32_t gone = time_ms() - sleep_in_t;
	if (gone < SLEEP_IN_MS)
		wait_fed(SLEEP_IN_MS - gone);
	if (command(DCS_SLEEP_OUT, NULL, 0))
		recover();
	else
		wait_fed(SLEEP_OUT_MS);
}

void display_show(void)
{
	if (!started || panel_asleep || !ensure_active())
		return;
	frame_wait();
	command(DCS_DISPLAY_ON, NULL, 0);
	delay_ms(DISPLAY_SWITCH_MS);
	backlight_restore();
}

void display_wake(void)
{
	display_wake_hidden();
	display_show();
}

int dsi_dcs_write(uint8_t cmd, const uint8_t *params, unsigned n)
{
	if (!started || !ensure_active())
		return -1;
	frame_wait();
	return command(cmd, params, n);
}

/* Commands go out in low power mode, as u-boot sends them, unless this
 * is turned off for the vendor kernel's high speed mode. */
void dsi_low_power(bool on)
{
	low_power = on;
}
