/* The SPI slave that the AP and the secure world's app are the masters of.
 * The hardware moves the words between the bus and two rings in memory,
 * and counts them for both sides. */
#include "asteroid.h"
#include "sensors/bg_proto.h"

#define SPIS_CTRL         (SPIS_BASE + 0x00)
#define SPIS_MODE         (SPIS_BASE + 0x04)
#define SPIS_IRQ_EN       (SPIS_BASE + 0x08)
#define SPIS_IRQ_CLR      (SPIS_BASE + 0x0c)
#define SPIS_STATUS       (SPIS_BASE + 0x10)
#define SPIS_ACCESS       (SPIS_BASE + 0x48)
#define SPIS_TX_BASE      (SPIS_BASE + 0x50)
#define SPIS_TX_FILL      (SPIS_BASE + 0x54)
#define SPIS_TX_COMMIT    (SPIS_BASE + 0x58)
#define SPIS_RX_BASE      (SPIS_BASE + 0x5c)
#define SPIS_RX_FILL      (SPIS_BASE + 0x60)
#define SPIS_RX_CONSUME   (SPIS_BASE + 0x64)
#define SPIS_LOADER_STATE (SPIS_BASE + 0x6c)
#define SPIS_LOADER_FLAGS (SPIS_BASE + 0x74)
#define SPIS_SLAVE_STATUS (SPIS_BASE + 0x7c)
#define SPIS_AUTO_CLEAR   (SPIS_BASE + 0x80)
#define SPIS_HOST_IRQS    (SPIS_BASE + 0x98)

#define CTRL_ENABLE    BIT(0)
#define CTRL_TX_FIFO   BIT(4)
#define CTRL_RX_FIFO   BIT(8)
#define MODE_AP        1
#define IRQ_ALL        7u
#define ST_IDLE        BIT(31)
#define ACCESS_LOADER  0x183u
#define HOST_LOADER    0x198u
#define HOST_IRQ_ALL   0x03ff0000u
#define LOADER_RUNNING BIT(26)
#define LOADER_FLAGS   (31u << 27)
/* Awake, running, and both FIFOs and the memory ready. */
#define SLAVE_READY  0xf8000000u
#define IDLE_WAIT_US 2000
/* The AP may still write the FIFO after it has read the status. */
#define CLOSING_MS     5
#define LINGER_MS      100
#define SELECT_WAIT_US 1000

enum spis_state {
	SPIS_AWAKE,
	SPIS_CLOSING,
	SPIS_SUSPENDED
};

static uint32_t tx_ring[BG_FIFO_WORDS], rx_ring[BG_FIFO_WORDS];
static unsigned tx_at, rx_at;
static bool line_high;
static enum spis_state spis_state;
static volatile bool used, selected;
static uint32_t used_t, closing_t;

static void set_output(unsigned pad, unsigned value)
{
	gpio_set(pad, value);
	gpio_config(pad, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
}

static void spis_irq(void)
{
	writel(readl(SPIS_STATUS) & IRQ_ALL, SPIS_IRQ_CLR);
	used = true;
}

static void start_fifos(void)
{
	writel(readl(SPIS_CTRL) | CTRL_TX_FIFO | CTRL_RX_FIFO, SPIS_CTRL);
	writel(readl(SPIS_CTRL) & ~(CTRL_TX_FIFO | CTRL_RX_FIFO), SPIS_CTRL);
	writel(BG_FIFO_WORDS, SPIS_TX_FILL);
	writel((uint32_t)(uintptr_t)tx_ring, SPIS_TX_BASE);
	writel(BG_FIFO_WORDS, SPIS_RX_FILL);
	writel((uint32_t)(uintptr_t)rx_ring, SPIS_RX_BASE);
	tx_at = rx_at = 0;
}

static void set_registers(void)
{
	writel(MODE_AP, SPIS_MODE);
	start_fifos();
	writel(IRQ_ALL, SPIS_IRQ_CLR);
	writel(IRQ_ALL, SPIS_IRQ_EN);
	writel(ACCESS_LOADER, SPIS_ACCESS);
	writel(HOST_LOADER | HOST_IRQ_ALL, SPIS_HOST_IRQS);
	writel(LOADER_RUNNING, SPIS_LOADER_STATE);
	writel(0, SPIS_AUTO_CLEAR);
	writel(LOADER_FLAGS, SPIS_LOADER_FLAGS);
}

static void set_ready(void)
{
	/* The status must not change under a transfer. */
	(void)reg_wait(SPIS_STATUS, ST_IDLE, ST_IDLE, IDLE_WAIT_US);
	writel(SLAVE_READY, SPIS_SLAVE_STATUS);
}

static void start(void)
{
	writel(readl(SPIS_CTRL) | CTRL_ENABLE | CTRL_TX_FIFO | CTRL_RX_FIFO, SPIS_CTRL);
	set_ready();
	irq_attach(IRQ_SPIS, spis_irq);
}

void spis_init(void)
{
	set_output(PAD_AP_IRQ, 0);
	set_output(PAD_CRASHED, 0);
	set_output(PAD_LOADER_IRQ, 0);
	set_registers();
	start();
	gpio_set(PAD_LOADER_IRQ, 1);
	set_output(PAD_READY, 1);
}

/* The low half is the ring's size and the high half the words in it. */
static unsigned read_tx_unread(void)
{
	return readl(SPIS_TX_FILL) >> 16;
}

static unsigned read_rx_waiting(void)
{
	return readl(SPIS_RX_FILL) >> 16;
}

static void select_irq(unsigned pad)
{
	gpio_irq_disable(pad);
	gpio_irq_ack(pad);
	selected = true;
}

static void resume(void)
{
	uint32_t state = irq_save();
	gpio_irq_disable(PAD_AP_CS);
	writel(readl(CLK_GATES) | GATE_SLAVES, CLK_GATES);
	/* The slave misses what is written before its clock runs. */
	delay_us(1);
	set_registers();
	/* Not in the middle of a transfer, whose start it has missed. */
	uint32_t start_t = time_us();
	while (!gpio_get(PAD_AP_CS) && time_us() - start_t < SELECT_WAIT_US)
		;
	gpio_config(PAD_AP_CS, PAD_FUNC_BUS, GPIO_INPUT, GPIO_PULL_NONE, 2);
	start();
	spis_state = SPIS_AWAKE;
	selected = false;
	used = true;
	irq_restore(state);
}

static void suspend(void)
{
	gpio_config(PAD_AP_CS, 0, GPIO_INPUT, GPIO_PULL_NONE, 2);
	gpio_irq_config(PAD_AP_CS, GPIO_IRQ_EDGE_BOTH, select_irq);
	gpio_irq_enable(PAD_AP_CS);
	writel(0, SPIS_CTRL);
	irq_mask(IRQ_SPIS);
	writel(0, SPIS_IRQ_EN);
	writel(IRQ_ALL, SPIS_IRQ_CLR);
	writel(readl(CLK_GATES) & ~GATE_SLAVES, CLK_GATES);
	spis_state = SPIS_SUSPENDED;
	/* Its edge may have come before the pad could see it. */
	if (!gpio_get(PAD_AP_CS))
		resume();
}

void spis_wake(void)
{
	if (spis_state == SPIS_SUSPENDED) {
		resume();
	} else if (spis_state == SPIS_CLOSING) {
		set_ready();
		spis_state = SPIS_AWAKE;
	}
}

static bool is_quiet(void)
{
	return !used && !line_high && !read_tx_unread() && !read_rx_waiting() &&
	       (readl(SPIS_STATUS) & ST_IDLE);
}

void spis_step_suspend(uint32_t now)
{
	if (spis_state == SPIS_SUSPENDED)
		return;
	uint32_t state = irq_save();
	if (!is_quiet()) {
		used = false;
		used_t = now;
		spis_wake();
	} else if (spis_state == SPIS_CLOSING) {
		if (now - closing_t >= CLOSING_MS)
			suspend();
	} else if (now - used_t >= LINGER_MS) {
		writel(0, SPIS_SLAVE_STATUS);
		spis_state = SPIS_CLOSING;
		closing_t = now;
	}
	irq_restore(state);
}

bool spis_is_suspended(void)
{
	return spis_state == SPIS_SUSPENDED;
}

int spis_send(const uint32_t *words, unsigned count)
{
	spis_wake();
	used = true;
	unsigned unread = read_tx_unread();
	if (unread >= BG_FIFO_WORDS || count > BG_FIFO_WORDS - unread)
		return -EBUSY;
	for (unsigned i = 0; i < count; i++) {
		tx_ring[tx_at] = words[i];
		tx_at = (tx_at + 1) % BG_FIFO_WORDS;
	}
	dmb();
	writel(count, SPIS_TX_COMMIT);
	/* The AP takes a rising edge awake and the level asleep: words that
	 * come as it ends its reading need an edge of their own. */
	if (line_high) {
		gpio_set(PAD_AP_IRQ, 0);
		delay_us(1);
	}
	gpio_set(PAD_AP_IRQ, 1);
	line_high = true;
	return 0;
}

unsigned spis_receive(uint32_t *words, unsigned count_max)
{
	if (selected)
		spis_wake();
	if (spis_is_suspended())
		return 0;
	unsigned count = read_rx_waiting();
	if (count > BG_FIFO_WORDS)
		return 0;
	if (count > count_max)
		count = count_max;
	dmb();
	for (unsigned i = 0; i < count; i++) {
		words[i] = rx_ring[rx_at];
		rx_at = (rx_at + 1) % BG_FIFO_WORDS;
	}
	if (count)
		writel(count, SPIS_RX_CONSUME);
	return count;
}

bool spis_is_drained(void)
{
	return spis_is_suspended() || !read_tx_unread();
}

void spis_report_crash(unsigned exception, uint32_t address)
{
	spis_wake();
	(void)reg_wait(SPIS_STATUS, ST_IDLE, ST_IDLE, IDLE_WAIT_US);
	writel(SLAVE_READY | BG_CRASH_STATUS(exception, address), SPIS_SLAVE_STATUS);
}

void spis_poll(void)
{
	if (!line_high || !spis_is_drained())
		return;
	gpio_set(PAD_AP_IRQ, 0);
	line_high = false;
}
