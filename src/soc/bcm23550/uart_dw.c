/* The BCM23550's DesignWare 8250 UARTs: 0 is the debug UART at 26 MHz, 1
 * the Bluetooth chip's at 48 MHz. Reception is by interrupt into a ring;
 * sending waits for room in the FIFO. With flow control the UART itself
 * drops RTS as its FIFO fills and stops sending while CTS is high. The
 * line control register ignores writes while the UART is busy. The
 * receive FIFO level is what says there is data, as the data ready bit
 * is not always set with it. */
#include "asteroid.h"
#include "sched.h"

#define RBR 0x00
#define THR 0x00
#define DLL 0x00
#define IER 0x04
#define DLH 0x04
#define IIR 0x08
#define FCR 0x08
#define LCR 0x0c
#define MCR 0x10
#define LSR 0x14
#define MSR 0x18
#define USR 0x7c
#define RFL 0x84

#define IER_RX         (BIT(0) | BIT(2))
#define IIR_ID         0x0f
#define IIR_BUSY       0x07 /* a write to the busy UART, cleared by reading USR */
#define IIR_RX_TIMEOUT 0x0c
#define FCR_ENABLE     0x01
#define FCR_EMPTY      0x06
#define FCR_RX_HALF    0x80
#define LCR_8N1        0x03
#define LCR_DLAB       0x80
#define MCR_RTS        BIT(1)
#define MCR_AFE        BIT(5)
#define LSR_OVERRUN    BIT(1)
#define LSR_TX_EMPTY   BIT(6)
#define MSR_CTS        BIT(4)
#define USR_BUSY       BIT(0)
#define USR_TX_ROOM    BIT(1)

/* The clock manager of the slave peripherals. */
#define CCU_POLICY0_MASK 0x10
#define CCU_DIV_TRIG     0xafc
#define GATE_APB_EN      BIT(0)
#define GATE_APB_SW      BIT(1)
#define GATE_EN          BIT(2)
#define GATE_SW          BIT(3)
#define GATE_APB_STATUS  BIT(16)
#define GATE_STATUS      BIT(18)

#define TX_TIMEOUT_MS    1000
#define DRAIN_TIMEOUT_MS 100
#define RING             4096u
#define UARTS            2

static const struct port {
	uint32_t base, clk_hz;
	uint16_t irq;
	uint16_t gate, div, div_val; /* in the clock manager */
	uint8_t trig_bit, policy_bit;
} ports[UARTS] = {
	/* The 26 MHz crystal. */
	{ UARTB_BASE, 26000000, IRQ_UARTB, 0x400, 0xa10, 0x0000, 2, 20 },
	/* The 156 MHz reference over 3.25. */
	{ UARTB2_BASE, 48000000, IRQ_UARTB2, 0x404, 0xa14, 0x2402, 3, 19 },
};

struct uart {
	bool up, flow, held;
	uint8_t ring[RING];
	volatile uint32_t head, tail;
	uint32_t rx, tx, overruns, dropped;
};

static struct uart uarts[UARTS];

static struct uart *get(unsigned n)
{
	return n < UARTS && uarts[n].up ? &uarts[n] : NULL;
}

static uint32_t rd(unsigned n, uint32_t reg)
{
	return readl(ports[n].base + reg);
}

static void wr(unsigned n, uint32_t reg, uint32_t v)
{
	writel(v, ports[n].base + reg);
}

/* Reading the line status clears the overrun flag, so each read counts it. */
static uint32_t line_status(unsigned n)
{
	uint32_t lsr = rd(n, LSR);
	if (lsr & LSR_OVERRUN)
		uarts[n].overruns++;
	return lsr;
}

static void put(struct uart *u, uint8_t c)
{
	uint32_t next = (u->head + 1) % RING;
	if (next == u->tail) {
		u->dropped++;
		return;
	}
	u->ring[u->head] = c;
	barrier();
	u->head = next;
	u->rx++;
}

static unsigned drain(unsigned n)
{
	unsigned got = 0;
	for (; rd(n, RFL); got++)
		put(&uarts[n], (uint8_t)rd(n, RBR));
	return got;
}

static void service(unsigned n)
{
	sched_irq();
	uint32_t id = rd(n, IIR) & IIR_ID;
	if (id == IIR_BUSY)
		(void)rd(n, USR);
	line_status(n);
	if (!drain(n) && id == IIR_RX_TIMEOUT) {
		/* Only a read of the buffer ends a timeout with nothing in
		 * the FIFO; a byte that came in meanwhile is kept. */
		uint32_t level = rd(n, RFL);
		uint8_t c = (uint8_t)rd(n, RBR);
		if (level)
			put(&uarts[n], c);
	}
}

static void uartb_irq(void)
{
	service(0);
}

static void uartb2_irq(void)
{
	service(1);
}

/* Flow control as set, or RTS held up by hand. Auto flow control goes
 * off first, as it drives RTS while it is on. */
static void set_lines(unsigned n)
{
	const struct uart *u = &uarts[n];
	if (u->held) {
		wr(n, MCR, MCR_RTS);
		wr(n, MCR, 0);
	} else {
		wr(n, MCR, u->flow ? MCR_AFE | MCR_RTS : MCR_RTS);
	}
}

static uint32_t divisor(const struct port *p, uint32_t baud)
{
	if (!baud || baud > p->clk_hz / 16)
		return 0;
	uint32_t div = (p->clk_hz + 8 * baud) / (16 * baud);
	if (!div || div > 0xffff)
		return 0;
	uint32_t real = p->clk_hz / (16 * div);
	uint32_t off = real > baud ? real - baud : baud - real;
	return off <= baud / 33 ? div : 0;
}

/* Each write of the line control register is read back; after one that
 * did not take, the FIFOs are emptied and it is tried again. */
static bool set_divisor(unsigned n, uint32_t div)
{
	uint32_t t0 = time_ms();
	for (;;) {
		if (!(rd(n, USR) & USR_BUSY)) {
			wr(n, LCR, LCR_8N1 | LCR_DLAB);
			bool open = rd(n, LCR) == (LCR_8N1 | LCR_DLAB);
			if (open) {
				wr(n, DLL, div & 0xff);
				wr(n, DLH, div >> 8);
			}
			wr(n, LCR, LCR_8N1);
			if (open && rd(n, LCR) == LCR_8N1)
				return true;
		}
		if (time_ms() - t0 > DRAIN_TIMEOUT_MS)
			return false;
		wr(n, FCR, FCR_ENABLE | FCR_RX_HALF | FCR_EMPTY);
		(void)rd(n, USR);
	}
}

static bool clock_on(const struct port *p)
{
	uint32_t gate = KPS_CCU_BASE + p->gate;
	ccu_unlock(KPS_CCU_BASE);
	bool ok = ccu_policy_mask(KPS_CCU_BASE, CCU_POLICY0_MASK, BIT(p->policy_bit), true);
	/* Gated by software, and enabled before the divider trigger can latch. */
	writel(readl(gate) | GATE_APB_SW | GATE_SW, gate);
	ok &= ccu_gate(KPS_CCU_BASE, p->gate, GATE_APB_EN, GATE_APB_STATUS, true);
	ok &= ccu_gate(KPS_CCU_BASE, p->gate, GATE_EN, GATE_STATUS, true);
	if (ok) {
		writel((readl(KPS_CCU_BASE + p->div) & BIT(31)) | p->div_val,
		       KPS_CCU_BASE + p->div);
		ccu_div_trigger(KPS_CCU_BASE, CCU_DIV_TRIG, BIT(p->trig_bit));
	}
	ccu_lock(KPS_CCU_BASE);
	return ok;
}

static void clock_off(const struct port *p)
{
	ccu_gate(KPS_CCU_BASE, p->gate, GATE_EN, GATE_STATUS, false);
	ccu_gate(KPS_CCU_BASE, p->gate, GATE_APB_EN, GATE_APB_STATUS, false);
}

/* The pads are the board table's work: first_gpio and func are not used
 * here. */
int uart_init(unsigned n, unsigned first_gpio, unsigned func, uint32_t baud, bool flow)
{
	static void (*const irqs[UARTS])(void) = { uartb_irq, uartb2_irq };
	if (n >= UARTS)
		return -EINVAL;
	const struct port *p = &ports[n];
	struct uart *u = &uarts[n];
	uint32_t div = divisor(p, baud);
	if (!div)
		return -EINVAL;
	irq_mask(p->irq);
	u->up = false;
	if (!clock_on(p)) {
		log_printf("uart%u: clock stays off\n", n);
		return -ETIMEDOUT;
	}
	u->head = u->tail = 0;
	u->rx = u->tx = u->overruns = u->dropped = 0;
	u->flow = flow;
	u->held = false;
	wr(n, IER, 0);
	wr(n, FCR, FCR_ENABLE | FCR_EMPTY);
	wr(n, MCR, 0);
	if (!set_divisor(n, div)) {
		log_printf("uart%u: stays busy, usr %02lx\n", n, rd(n, USR));
		return -ETIMEDOUT;
	}
	wr(n, FCR, FCR_ENABLE | FCR_RX_HALF);
	wr(n, FCR, FCR_ENABLE | FCR_RX_HALF | FCR_EMPTY);
	(void)rd(n, LSR);
	(void)rd(n, RBR);
	(void)rd(n, IIR);
	(void)rd(n, MSR);
	(void)rd(n, USR);
	u->up = true;
	set_lines(n);
	wr(n, IER, IER_RX);
	irq_attach(p->irq, irqs[n]);
	return 0;
}

int uart_set_baud(unsigned n, uint32_t baud)
{
	struct uart *u = get(n);
	uint32_t div = u ? divisor(&ports[n], baud) : 0;
	if (!div)
		return -EINVAL;
	uint32_t t0 = time_ms();
	while (!(line_status(n) & LSR_TX_EMPTY))
		if (time_ms() - t0 > DRAIN_TIMEOUT_MS)
			return -ETIMEDOUT;
	uint32_t flags = irq_save();
	bool held = u->held;
	u->held = true;
	set_lines(n);
	drain(n);
	bool ok = set_divisor(n, div);
	u->held = held;
	set_lines(n);
	irq_restore(flags);
	return ok ? 0 : -ETIMEDOUT;
}

int uart_write(unsigned n, const uint8_t *p, unsigned len)
{
	struct uart *u = get(n);
	if (!u)
		return -EINVAL;
	uint32_t t0 = time_ms();
	for (unsigned i = 0; i < len;) {
		if (!(rd(n, USR) & USR_TX_ROOM)) {
			if (time_ms() - t0 > TX_TIMEOUT_MS)
				return -ETIMEDOUT;
			continue;
		}
		wr(n, THR, p[i++]);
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
	return k;
}

static void hold(unsigned n, bool on)
{
	struct uart *u = get(n);
	if (!u || u->held == on)
		return;
	u->held = on;
	set_lines(n);
}

void uart_hold_rfr(unsigned n, bool on)
{
	hold(n, on);
}

void uart_hold_rx(unsigned n, bool on)
{
	hold(n, on);
}

/* Whether the other side lets this one send. */
bool uart_is_cts_active(unsigned uart)
{
	return get(uart) && (rd(uart, MSR) & MSR_CTS);
}

void uart_stop(unsigned n)
{
	struct uart *u = get(n);
	if (!u)
		return;
	irq_detach(ports[n].irq);
	wr(n, IER, 0);
	u->held = true;
	set_lines(n);
	u->up = false;
	clock_off(&ports[n]);
}

bool uart_is_idle(unsigned uart)
{
	struct uart *port = get(uart);
	return !port ||
	       ((line_status(uart) & LSR_TX_EMPTY) && !rd(uart, RFL) && port->head == port->tail);
}

void uart_get_stats(unsigned uart, struct uart_stats *stats)
{
	*stats = (struct uart_stats){ 0 };
	if (uart >= UARTS)
		return;
	const struct uart *port = &uarts[uart];
	*stats = (struct uart_stats){ .rx_bytes = port->rx,
				      .tx_bytes = port->tx,
				      .overruns = port->overruns,
				      .dropped = port->dropped };
}
