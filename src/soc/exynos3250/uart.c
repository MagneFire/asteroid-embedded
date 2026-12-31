#include "asteroid.h"
#include "sched.h"
#include "uart_div.h"

#define ULCON    0x00
#define UCON     0x04
#define UFCON    0x08
#define UMCON    0x0c
#define UTRSTAT  0x10
#define UERSTAT  0x14
#define UFSTAT   0x18
#define UMSTAT   0x1c
#define UTXH     0x20
#define URXH     0x24
#define UBRDIV   0x28
#define UFRACVAL 0x2c
#define UINTP    0x30
#define UINTM    0x38

#define ULCON_8N1     0x03
#define UCON_RX_IRQ   BIT(0)
#define UCON_TX_IRQ   BIT(2)
#define UCON_RX_ERR   BIT(6)
#define UCON_RX_TO    BIT(7)
#define UCON_RX_LEVEL BIT(8)
#define UCON_TX_LEVEL BIT(9)
#define UCON_ON \
	(UCON_RX_IRQ | UCON_TX_IRQ | UCON_RX_ERR | UCON_RX_TO | UCON_RX_LEVEL | UCON_TX_LEVEL)
#define UFCON_ENABLE     BIT(0)
#define UFCON_RESET      (BIT(1) | BIT(2))
#define UFCON_RX_TRIG    (1u << 4) /* a quarter of the FIFO */
#define UFCON_TX_TRIG    (1u << 8)
#define UMCON_RTS        BIT(0)
#define UMCON_AFC        BIT(4)
#define UMCON_AFC_AT     (1u << 5) /* RTS drops with an eighth of the FIFO left */
#define UTRSTAT_TX_EMPTY BIT(2)
#define UERSTAT_OVERRUN  BIT(0)
#define UFSTAT_RX_COUNT  0xffu
#define UFSTAT_RX_FULL   BIT(8)
#define UFSTAT_TX_FULL   BIT(24)
#define UMSTAT_CTS       BIT(0)
#define UINT_RX          BIT(0)
#define UINT_ERR         BIT(1)
#define UINT_ALL         0xfu

#define CMU_SRC_PERIL0      (CMU_BASE + 0xc250u)
#define CMU_SRC_MASK_PERIL0 (CMU_BASE + 0xc350u)
#define CMU_DIV_PERIL0      (CMU_BASE + 0xc550u)
#define CMU_DIV_STAT_PERIL0 (CMU_BASE + 0xc650u)
#define CMU_GATE_SCLK_PERIL (CMU_BASE + 0xc850u)
#define SEL_MPLL_PRE        6u
#define SCLK_MAX_HZ         100000000u

#define TX_TIMEOUT_MS    1000
#define DRAIN_TIMEOUT_MS 100
#define RING             4096u
#define FIFO_SIZE        256u

static struct uart {
	bool up, flow, held, rx_masked;
	uint32_t clk_hz, div, frac;
	uint8_t first_gpio, func;
	uint8_t ring[RING];
	volatile uint32_t head, tail;
	uint32_t rx, tx, overruns, errors, holds;
} uart0;

static struct uart *get(unsigned n)
{
	return !n && uart0.up ? &uart0 : NULL;
}

static uint32_t rd(uint32_t reg)
{
	return readl(UART_BASE(0) + reg);
}

static void wr(uint32_t reg, uint32_t v)
{
	writel(v, UART_BASE(0) + reg);
}

static bool ring_is_full(const struct uart *port)
{
	return (port->head + 1) % RING == port->tail;
}

static void put(struct uart *u, uint8_t c)
{
	u->ring[u->head] = c;
	barrier();
	u->head = (u->head + 1) % RING;
	u->rx++;
}

static unsigned rx_level(void)
{
	uint32_t st = rd(UFSTAT);
	return st & UFSTAT_RX_FULL ? FIFO_SIZE : st & UFSTAT_RX_COUNT;
}

static void drain(void)
{
	bool full = ring_is_full(&uart0);
	for (unsigned level = rx_level(); level && !full; level = rx_level())
		for (; level && !full; level--) {
			put(&uart0, (uint8_t)rd(URXH));
			full = ring_is_full(&uart0);
		}
	uart0.holds += full && !uart0.rx_masked;
	uart0.rx_masked = full;
	/* The interrupt does not clear while the FIFO holds data. */
	wr(UINTM, UINT_ALL & ~(full ? UINT_ERR : UINT_RX | UINT_ERR));
}

static void service(void)
{
	sched_irq();
	uint32_t pend = rd(UINTP);
	if (pend & UINT_ERR) {
		uint32_t err = rd(UERSTAT);
		if (err & UERSTAT_OVERRUN)
			uart0.overruns++;
		else if (err)
			uart0.errors++;
	}
	drain();
	wr(UINTP, pend);
}

static void set_lines(void)
{
	wr(UMCON, uart0.held ? 0 : uart0.flow ? UMCON_AFC | UMCON_AFC_AT | UMCON_RTS : UMCON_RTS);
}

static void gates(bool on)
{
	uint32_t flags = irq_save();
	uint32_t ip = readl(CMU_GATE_IP_PERIL), sclk = readl(CMU_GATE_SCLK_PERIL);
	writel(on ? ip | GATE_UART(0) : ip & ~GATE_UART(0), CMU_GATE_IP_PERIL);
	writel(on ? sclk | BIT(0) : sclk & ~BIT(0), CMU_GATE_SCLK_PERIL);
	irq_restore(flags);
}

static uint32_t sclk_setup(void)
{
	uint32_t got, ratio = uart_calc_sclk_ratio(cmu_read_mpll_pre_hz(), SCLK_MAX_HZ, &got);
	uint32_t flags = irq_save();
	writel((readl(CMU_SRC_PERIL0) & ~0xfu) | SEL_MPLL_PRE, CMU_SRC_PERIL0);
	writel(readl(CMU_SRC_MASK_PERIL0) | BIT(0), CMU_SRC_MASK_PERIL0);
	writel((readl(CMU_DIV_PERIL0) & ~0xfu) | ratio, CMU_DIV_PERIL0);
	irq_restore(flags);
	if (!reg_wait(CMU_DIV_STAT_PERIL0, BIT(0), 0, 1000))
		log_printf("uart0: sclk divider still changing, stat %08lx\n",
			   readl(CMU_DIV_STAT_PERIL0));
	return got;
}

static bool tx_drained(void)
{
	return reg_wait(UART_BASE(0) + UTRSTAT, UTRSTAT_TX_EMPTY, UTRSTAT_TX_EMPTY,
			DRAIN_TIMEOUT_MS * 1000);
}

static void pins(const struct uart *u, bool on)
{
	unsigned count = u->flow ? 4 : 2;
	for (unsigned i = 0; i < count; i++)
		gpio_config(u->first_gpio + i, on ? u->func : 0, GPIO_INPUT,
			    on ? GPIO_PULL_NONE : GPIO_PULL_DOWN, 2);
}

static void setup(void)
{
	wr(UINTM, UINT_ALL);
	wr(UCON, 0);
	wr(UFCON, UFCON_ENABLE | UFCON_RESET);
	wr(UFCON, UFCON_ENABLE | UFCON_RX_TRIG | UFCON_TX_TRIG);
	delay_us(1);
	wr(ULCON, ULCON_8N1);
	wr(UBRDIV, uart0.div);
	wr(UFRACVAL, uart0.frac);
	set_lines();
	(void)rd(UERSTAT);
	wr(UINTP, UINT_ALL);
}

static void enable_uart(void)
{
	wr(UCON, UCON_ON);
	wr(UINTM, UINT_ALL & ~(UINT_RX | UINT_ERR));
}

void uart_resume(void)
{
	if (uart0.up) {
		setup();
		enable_uart();
	}
}

/* RXD, TXD, then CTS and RTS with flow control. */
int uart_init(unsigned n, unsigned first_gpio, unsigned func, uint32_t baud, bool flow)
{
	if (n || !func)
		return -EINVAL;
	struct uart *port = &uart0;
	irq_mask(IRQ_UART(0));
	port->up = false;
	gates(true);
	port->clk_hz = sclk_setup();
	uint32_t div, frac, got;
	if (!uart_calc_baud_div(port->clk_hz, baud, &div, &frac, &got)) {
		log_printf("uart0: no divider for %lu baud from %lu Hz\n", baud, port->clk_hz);
		gates(false);
		return -EINVAL;
	}
	port->head = port->tail = 0;
	port->rx = port->tx = port->overruns = port->errors = port->holds = 0;
	port->flow = flow;
	port->held = port->rx_masked = false;
	port->first_gpio = (uint8_t)first_gpio;
	port->func = (uint8_t)func;
	port->div = div;
	port->frac = frac;
	setup();
	pins(port, true);
	port->up = true;
	enable_uart();
	irq_attach(IRQ_UART(0), service);
	log_printf("uart0: %lu baud (%lu) from %lu Hz%s\n", baud, got, port->clk_hz,
		   flow ? ", flow control" : "");
	return 0;
}

int uart_set_baud(unsigned n, uint32_t baud)
{
	struct uart *u = get(n);
	uint32_t div, frac, got;
	if (!u || !uart_calc_baud_div(u->clk_hz, baud, &div, &frac, &got))
		return -EINVAL;
	if (!tx_drained())
		return -ETIMEDOUT;
	uint32_t flags = irq_save();
	bool held = u->held;
	u->held = true;
	set_lines();
	drain();
	u->div = div;
	u->frac = frac;
	wr(UBRDIV, div);
	wr(UFRACVAL, frac);
	u->held = held;
	set_lines();
	irq_restore(flags);
	return 0;
}

int uart_write(unsigned n, const uint8_t *p, unsigned len)
{
	struct uart *u = get(n);
	if (!u)
		return -EINVAL;
	uint32_t t0 = time_ms();
	for (unsigned i = 0; i < len;) {
		if (rd(UFSTAT) & UFSTAT_TX_FULL) {
			if (time_ms() - t0 > TX_TIMEOUT_MS)
				return -ETIMEDOUT;
			continue;
		}
		wr(UTXH, p[i++]);
		t0 = time_ms();
	}
	u->tx += len;
	return 0;
}

unsigned uart_read(unsigned n, uint8_t *p, unsigned len)
{
	struct uart *u = get(n);
	unsigned k = 0;
	if (!u)
		return 0;
	while (k < len && u->tail != u->head) {
		barrier();
		p[k++] = u->ring[u->tail];
		barrier();
		u->tail = (u->tail + 1) % RING;
	}
	if (k && u->rx_masked) {
		uint32_t flags = irq_save();
		drain();
		irq_restore(flags);
	}
	return k;
}

static void hold(unsigned n, bool on)
{
	struct uart *u = get(n);
	if (!u || u->held == on)
		return;
	u->held = on;
	set_lines();
}

void uart_hold_rfr(unsigned n, bool on)
{
	hold(n, on);
}

void uart_hold_rx(unsigned n, bool on)
{
	hold(n, on);
}

bool uart_is_cts_active(unsigned uart)
{
	return get(uart) && (rd(UMSTAT) & UMSTAT_CTS);
}

/* Pulled down as inputs, so nothing drives a chip that goes off next. */
void uart_stop(unsigned n)
{
	struct uart *u = get(n);
	if (!u)
		return;
	irq_detach(IRQ_UART(0));
	wr(UINTM, UINT_ALL);
	u->held = true;
	set_lines();
	tx_drained();
	wr(UCON, 0);
	pins(u, false);
	u->up = false;
	gates(false);
}

bool uart_is_idle(unsigned uart)
{
	struct uart *port = get(uart);
	return !port ||
	       ((rd(UTRSTAT) & UTRSTAT_TX_EMPTY) && !rx_level() && port->head == port->tail);
}

void uart_get_stats(unsigned uart, struct uart_stats *stats)
{
	*stats = (struct uart_stats){ .rx_bytes = uart0.rx,
				      .tx_bytes = uart0.tx,
				      .overruns = uart0.overruns,
				      .errors = uart0.errors,
				      .holds = uart0.holds };
}
