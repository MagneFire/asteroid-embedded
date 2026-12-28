/* I2C master on the BCM23550's four BSC controllers, buses 0 to 3 for
 * BSC1 to BSC4, from the 13 MHz reference. The controller takes one step
 * at a time (a start, restart or stop, a byte out or a byte in) and ends
 * each with a session done interrupt, from which a transfer is stepped
 * on. The answer to every byte sent is checked, which the vendor's
 * polled path leaves out. The completion callback runs in interrupt
 * context. A step that gets nowhere is given up from the main loop, with
 * a controller reset and clocks by hand for a slave left holding the
 * data line; a bus may allow longer for a slave that holds the clock.
 * As in the vendor's driver, the controller's clock and pad outputs are
 * only on during a transfer, and its bus clock is gated by hardware. */
#include <string.h>
#include "asteroid.h"
#include "sched.h"

#define BSC_CS     0x20
#define BSC_TIM    0x24
#define BSC_DAT    0x28
#define BSC_TOUT   0x2c
#define BSC_RCM    0x30
#define BSC_TXFCR  0x3c
#define BSC_IER    0x44
#define BSC_ISR    0x48
#define BSC_CLKEN  0x4c
#define BSC_PADCTL 0x5c

#define CS_SDA      BIT(7)
#define CS_SCL      BIT(6)
#define CS_ACK      BIT(3) /* to send: a NAK; received: no answer */
#define CS_EN       BIT(0)
#define CS_IDLE     (CS_SDA | CS_SCL | CS_EN)
#define CMD_START   (CS_IDLE | 1u << 1)
#define CMD_RESTART (CMD_START | CS_ACK)
#define CMD_STOP    (CS_IDLE | 2u << 1)
#define CMD_READ    (CS_IDLE | 3u << 1)

#define INT_NOACK   BIT(0)
#define INT_ERR     BIT(2) /* the controller's bus timeout */
#define INT_DONE    BIT(3)
#define INT_CMDBUSY BIT(7) /* a write to CS or DAT still on its way */
#define INT_USED    (INT_NOACK | INT_ERR | INT_DONE)
#define INT_ALL     0x1f

/* SCL from 13 MHz at 100 and 400 kHz. */
#define TIM_STANDARD       0xf2
#define TIM_FAST           0xf6
#define CLKEN_ON           BIT(0)
#define CLKEN_M_N          (1u << 4 | 1u << 1)
#define CLKEN_NO_AUTOSENSE BIT(7)
#define TOUT_ENABLE        BIT(7)
#define TOUT_MAX           (7u << 8 | 0x7f)
#define RCM_LSB0           BIT(1)
#define RCM_THIGH          BIT(7) /* keeps SCL's high time across a stretch */
#define TXFCR_FLUSH        BIT(7)
#define PADCTL_OFF         BIT(2)

/* The clock manager of the slave peripherals. */
#define CCU_POLICY0_MASK 0x10
#define CCU_DIV_TRIG     0xafc
#define CCU_SRC_REF_13M  4
#define GATE_APB_EN      BIT(0)
#define GATE_APB_SW      BIT(1)
#define GATE_EN          BIT(2)
#define GATE_SW          BIT(3)
#define GATE_APB_HYST    (BIT(8) | BIT(9))
#define GATE_APB_STATUS  BIT(16)
#define GATE_STATUS      BIT(18)
#define PAD_FUNC(f)      ((f) << 8)
#define PAD_PULL_UP      BIT(5)

#define SPEED_STANDARD    100000
#define SPEED_FAST_FROM   380000
#define TIMEOUT_MS        20
#define BUSY_WAIT_MS      50
#define LOG_MS            1000
#define CMDBUSY_US        1000
#define STOP_US           100
#define BUS_CLEAR_CLOCKS  9
#define BUS_CLEAR_HALF_US 5
#define MAX_WRITE         64
#define MAX_READ          256
#define BUSES             4

/* SDA is the GPIO after SCL's on every bus. */
static const struct bsc {
	uint32_t base;
	uint16_t irq;
	uint16_t gate, div; /* in the clock manager */
	uint8_t trig_bit, policy_bit;
	uint16_t scl_pad, sda_pad;
	uint8_t scl_gpio, gpio_func;
} controllers[BUSES] = {
	{ BSC1_BASE, IRQ_BSC1, 0x458, 0xa64, 23, 24, 0x008, 0x00c, 51, 4 },
	{ BSC2_BASE, IRQ_BSC2, 0x45c, 0xa68, 24, 23, 0x07c, 0x080, 16, 0 },
	{ BSC3_BASE, IRQ_BSC3, 0x470, 0xa7c, 18, 29, 0x0dc, 0x0e0, 39, 4 },
	{ BSC4_BASE, IRQ_BSC4, 0x474, 0xa80, 19, 30, 0x0d8, 0x0e4, 41, 4 },
};

enum step {
	STEP_START,
	STEP_ADDR_W,
	STEP_DATA,
	STEP_RESTART,
	STEP_ADDR_R,
	STEP_READ,
	STEP_STOP
};

struct bus {
	bool ready;
	uint32_t tim;
	uint32_t stretch_ms; /* allowed while the slave holds the clock, 0 for none */
	uint32_t logged_t;

	struct {
		volatile bool busy;
		enum step step;
		uint8_t write_buf[MAX_WRITE];
		unsigned write_len, write_pos;
		uint8_t *read_buf;
		unsigned read_len, read_pos;
		uint8_t addr;
		bool nack;
		int result;
		volatile uint32_t stepped_t;
		i2c_done_fn done;
		void *ctx;
	} xfer;

	/* A failure seen in interrupt context, logged by i2c_poll. */
	volatile uint32_t failed;
	/* Seen when the controller was put to rest, also logged there. */
	volatile uint8_t rest_failed;
};

#define REST_CMDBUSY BIT(0)
#define REST_CLOCK   BIT(1)

static struct bus buses[BUSES];

static unsigned index_of(const struct bus *b)
{
	return (unsigned)(b - buses);
}

static uint32_t rd(const struct bus *b, uint32_t reg)
{
	return readl(controllers[index_of(b)].base + reg);
}

static void wr(const struct bus *b, uint32_t reg, uint32_t v)
{
	writel(v, controllers[index_of(b)].base + reg);
}

static struct bus *get_bus(unsigned index)
{
	return index < BUSES && buses[index].ready ? &buses[index] : NULL;
}

/* CS and DAT cross into the bus clock: the next write waits for the last. */
static bool wait_cmd(const struct bus *b)
{
	return reg_wait(controllers[index_of(b)].base + BSC_ISR, INT_CMDBUSY, 0, CMDBUSY_US);
}

static void write_cs(const struct bus *b, uint32_t v)
{
	wait_cmd(b);
	wr(b, BSC_CS, v);
}

/* Autosense lets a slave stretch the clock, up to the controller's own
 * timeout unless the bus allows longer. */
static void autosense(const struct bus *b, bool on)
{
	wr(b, BSC_CLKEN, CLKEN_M_N | CLKEN_ON | (on ? 0 : CLKEN_NO_AUTOSENSE));
	wr(b, BSC_TOUT, TOUT_MAX | (on && !b->stretch_ms ? TOUT_ENABLE : 0));
}

static void setup(const struct bus *b)
{
	wr(b, BSC_IER, 0);
	wait_cmd(b);
	wr(b, BSC_CS, CS_SDA | CS_SCL); /* without CS_EN: in reset */
	wr(b, BSC_TIM, b->tim);
	wr(b, BSC_CLKEN, CLKEN_M_N | CLKEN_NO_AUTOSENSE);
	wr(b, BSC_TXFCR, TXFCR_FLUSH);
	wr(b, BSC_TXFCR, 0);
	wr(b, BSC_RCM, RCM_THIGH | RCM_LSB0);
	wr(b, BSC_ISR, INT_ALL);
	autosense(b, false);
	write_cs(b, CS_IDLE);
	wait_cmd(b);
	wr(b, BSC_PADCTL, rd(b, BSC_PADCTL) & ~PADCTL_OFF);
}

static void line(const struct bsc *c, unsigned gpio, bool high)
{
	gpio_config(gpio, c->gpio_func, high ? GPIO_INPUT : GPIO_OUTPUT, GPIO_PULL_UP, 2);
	if (!high)
		gpio_set(gpio, 0);
	delay_us(BUS_CLEAR_HALF_US);
}

/* Clocks by hand, then a stop, for a slave that was cut off in the
 * middle of a byte and holds the data line. The lines are only ever
 * pulled low. */
static void bus_clear(const struct bsc *c)
{
	unsigned scl = c->scl_gpio, sda = scl + 1;
	uint32_t scl_pad = pad_read(c->scl_pad), sda_pad = pad_read(c->sda_pad);
	gpio_set(scl, 0);
	gpio_set(sda, 0);
	gpio_config(scl, c->gpio_func, GPIO_INPUT, GPIO_PULL_UP, 2);
	gpio_config(sda, c->gpio_func, GPIO_INPUT, GPIO_PULL_UP, 2);
	pad_write(c->scl_pad, PAD_FUNC(c->gpio_func) | PAD_PULL_UP);
	pad_write(c->sda_pad, PAD_FUNC(c->gpio_func) | PAD_PULL_UP);
	delay_us(BUS_CLEAR_HALF_US);
	if (!gpio_get(sda)) {
		for (unsigned i = 0; i < BUS_CLEAR_CLOCKS && !gpio_get(sda); i++) {
			line(c, scl, false);
			line(c, scl, true);
		}
		line(c, scl, false);
		line(c, sda, false);
		line(c, scl, true);
		line(c, sda, true);
	}
	pad_write(c->scl_pad, scl_pad);
	pad_write(c->sda_pad, sda_pad);
}

static void recover(const struct bus *b)
{
	write_cs(b, CMD_STOP);
	delay_us(STOP_US);
	bus_clear(&controllers[index_of(b)]);
	setup(b);
}

/* The controller is set up again each time, as nothing says what it
 * keeps while its clock is off. */
static bool wake(const struct bus *b)
{
	const struct bsc *c = &controllers[index_of(b)];
	if (!ccu_gate(KPS_CCU_BASE, c->gate, GATE_EN, GATE_STATUS, true)) {
		ccu_gate(KPS_CCU_BASE, c->gate, GATE_EN, GATE_STATUS, false);
		return false;
	}
	setup(b);
	return true;
}

/* A write to CS still crossing when the clock stops could stay latched
 * into the next transfer. One that never crosses is left for the next
 * wake's controller reset. */
static void rest(struct bus *b)
{
	uint8_t failed = wait_cmd(b) ? 0 : REST_CMDBUSY;
	wr(b, BSC_PADCTL, rd(b, BSC_PADCTL) | PADCTL_OFF);
	if (!ccu_gate(KPS_CCU_BASE, controllers[index_of(b)].gate, GATE_EN, GATE_STATUS, false))
		failed |= REST_CLOCK;
	b->rest_failed |= failed;
}

static void rest_report(struct bus *b)
{
	uint32_t flags = irq_save();
	uint8_t failed = b->rest_failed;
	b->rest_failed = 0;
	irq_restore(flags);
	if (failed)
		log_printf("i2c%u: %s at rest, gate %08lx\n", index_of(b),
			   failed & REST_CMDBUSY ? "command stuck" : "clock stays on",
			   readl(KPS_CCU_BASE + controllers[index_of(b)].gate));
}

static void sync_done(int err, void *ctx)
{
	*(volatile int *)ctx = err;
}

static void finish(struct bus *b, int err)
{
	i2c_done_fn done = b->xfer.done;
	void *ctx = b->xfer.ctx;
	wr(b, BSC_IER, 0);
	autosense(b, false);
	rest(b);
	b->xfer.busy = false;
	if (!done)
		return;
	if (done != sync_done)
		sched_irq();
	done(err, ctx);
}

/* Starts the next step, which ends in a session done of its own. */
static void step(struct bus *b, enum step next, uint32_t reg, uint32_t v)
{
	b->xfer.step = next;
	b->xfer.nack = false;
	b->xfer.stepped_t = time_ms();
	wait_cmd(b);
	wr(b, BSC_ISR, INT_DONE | INT_NOACK);
	wr(b, reg, v);
}

static void command(struct bus *b, enum step next, uint32_t cmd)
{
	step(b, next, BSC_CS, cmd);
}

static void send(struct bus *b, enum step next, unsigned byte)
{
	step(b, next, BSC_DAT, byte);
}

static void advance(struct bus *b)
{
	switch (b->xfer.step) {
	case STEP_ADDR_W:
	case STEP_DATA:
	case STEP_ADDR_R:
		if (b->xfer.nack || (rd(b, BSC_CS) & CS_ACK)) {
			b->xfer.result = -ENODEV;
			b->failed = INT_NOACK;
			command(b, STEP_STOP, CMD_STOP);
			return;
		}
		break;
	default:
		/* A command stays in the register until it is cleared. */
		write_cs(b, CS_IDLE);
		break;
	}
	switch (b->xfer.step) {
	case STEP_START:
		if (b->xfer.write_len)
			send(b, STEP_ADDR_W, (unsigned)b->xfer.addr << 1);
		else
			send(b, STEP_ADDR_R, (unsigned)b->xfer.addr << 1 | 1);
		break;
	case STEP_ADDR_W:
	case STEP_DATA:
		if (b->xfer.write_pos < b->xfer.write_len)
			send(b, STEP_DATA, b->xfer.write_buf[b->xfer.write_pos++]);
		else if (b->xfer.read_len)
			command(b, STEP_RESTART, CMD_RESTART);
		else
			command(b, STEP_STOP, CMD_STOP);
		break;
	case STEP_RESTART:
		send(b, STEP_ADDR_R, (unsigned)b->xfer.addr << 1 | 1);
		break;
	case STEP_READ:
		wait_cmd(b);
		b->xfer.read_buf[b->xfer.read_pos++] = (uint8_t)rd(b, BSC_DAT);
		/* fall through */
	case STEP_ADDR_R:
		/* The last byte is answered with a NAK. */
		if (b->xfer.read_pos < b->xfer.read_len)
			command(b, STEP_READ,
				CMD_READ | (b->xfer.read_pos + 1 < b->xfer.read_len ? 0 : CS_ACK));
		else
			command(b, STEP_STOP, CMD_STOP);
		break;
	case STEP_STOP:
		finish(b, b->xfer.result);
		break;
	}
}

/* Nothing may follow advance or finish: the callback may have started the
 * next transfer. */
static void service(struct bus *b)
{
	uint32_t st = rd(b, BSC_ISR) & INT_USED;
	if (!st)
		return;
	wr(b, BSC_ISR, st);
	if (!b->xfer.busy)
		return;
	if (st & INT_ERR) {
		b->failed = INT_ERR;
		recover(b);
		finish(b, -ETIMEDOUT);
		return;
	}
	/* May come before the session done of the same byte. */
	if (st & INT_NOACK)
		b->xfer.nack = true;
	if (st & INT_DONE)
		advance(b);
}

static void bsc1_irq(void)
{
	service(&buses[0]);
}

static void bsc2_irq(void)
{
	service(&buses[1]);
}

static void bsc3_irq(void)
{
	service(&buses[2]);
}

static void bsc4_irq(void)
{
	service(&buses[3]);
}

static bool clock_on(const struct bsc *c)
{
	uint32_t gate = KPS_CCU_BASE + c->gate;
	ccu_unlock(KPS_CCU_BASE);
	bool ok = ccu_policy_mask(KPS_CCU_BASE, CCU_POLICY0_MASK, BIT(c->policy_bit), true);
	/* Gated by software, and enabled before the divider trigger can latch. */
	writel(readl(gate) | GATE_APB_SW | GATE_SW, gate);
	ok &= ccu_gate(KPS_CCU_BASE, c->gate, GATE_APB_EN, GATE_APB_STATUS, true);
	ok &= ccu_gate(KPS_CCU_BASE, c->gate, GATE_EN, GATE_STATUS, true);
	if (ok) {
		uint32_t div = KPS_CCU_BASE + c->div;
		writel((readl(div) & ~7u) | CCU_SRC_REF_13M, div);
		ccu_div_trigger(KPS_CCU_BASE, CCU_DIV_TRIG, BIT(c->trig_bit));
	}
	ccu_lock(KPS_CCU_BASE);
	return ok;
}

/* The pads are the board table's work: sda, scl and func are not used
 * here. */
int i2c_init(unsigned n, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	static void (*const irqs[BUSES])(void) = { bsc1_irq, bsc2_irq, bsc3_irq, bsc4_irq };
	if (n >= BUSES || bus_hz < SPEED_STANDARD)
		return I2C_REFUSED;
	struct bus *b = &buses[n];
	uint32_t tim = bus_hz >= SPEED_FAST_FROM ? TIM_FAST : TIM_STANDARD;
	if (b->ready && b->tim == tim)
		return 0;
	if (b->xfer.busy)
		return -EBUSY;
	if (!clock_on(&controllers[n])) {
		log_printf("i2c%u: clock stays off\n", n);
		return -EIO;
	}
	b->tim = tim;
	setup(b);
	rest(b);
	rest_report(b);
	uint32_t gate = KPS_CCU_BASE + controllers[n].gate;
	ccu_unlock(KPS_CCU_BASE);
	writel((readl(gate) & ~GATE_APB_SW) | GATE_APB_HYST, gate);
	ccu_lock(KPS_CCU_BASE);
	irq_attach(controllers[n].irq, irqs[n]);
	b->ready = true;
	return 0;
}

static bool log_due(struct bus *b)
{
	uint32_t now = time_ms();
	if (b->logged_t && now - b->logged_t < LOG_MS)
		return false;
	b->logged_t = now ? now : 1;
	return true;
}

static void report(struct bus *b, const char *what)
{
	if (!log_due(b))
		return;
	log_printf("i2c%u: %s, address %02x, step %u, cs %02lx, isr %02lx\n", index_of(b), what,
		   b->xfer.addr, (unsigned)b->xfer.step, rd(b, BSC_CS), rd(b, BSC_ISR));
}

int i2c_start(unsigned n, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn,
	      i2c_done_fn done, void *ctx)
{
	struct bus *port = get_bus(n);
	if (!port || wn > MAX_WRITE || rn > MAX_READ || (!wn && !rn))
		return I2C_REFUSED;
	uint32_t flags = irq_save();
	if (port->xfer.busy) {
		irq_restore(flags);
		return -EBUSY;
	}
	if (wn)
		memcpy(port->xfer.write_buf, w, wn);
	port->xfer.write_len = wn;
	port->xfer.write_pos = 0;
	port->xfer.read_buf = r;
	port->xfer.read_len = rn;
	port->xfer.read_pos = 0;
	port->xfer.addr = addr;
	port->xfer.result = 0;
	port->xfer.done = done;
	port->xfer.ctx = ctx;
	if (!wake(port)) {
		if (log_due(port))
			log_printf("i2c%u: clock stays off, gate %08lx\n", n,
				   readl(KPS_CCU_BASE + controllers[n].gate));
		irq_restore(flags);
		return -EIO;
	}
	port->xfer.busy = true;
	autosense(port, true);
	wr(port, BSC_ISR, INT_ALL);
	wr(port, BSC_IER, INT_USED);
	command(port, STEP_START, CMD_START);
	irq_restore(flags);
	return 0;
}

bool i2c_is_busy(unsigned bus)
{
	struct bus *port = get_bus(bus);
	return port && port->xfer.busy;
}

void i2c_set_timeout(unsigned n, uint32_t stretch_ms)
{
	struct bus *port = get_bus(n);
	if (port)
		port->stretch_ms = stretch_ms;
}

/* The time is per step, so a long transfer is not cut off. The stretch
 * allowance is not for a transfer that never got its start out. */
static bool timed_out(const struct bus *b)
{
	uint32_t waited = time_ms() - b->xfer.stepped_t;
	if (b->xfer.step != STEP_START && b->stretch_ms > TIMEOUT_MS)
		return waited > b->stretch_ms;
	return waited > TIMEOUT_MS;
}

void i2c_poll(unsigned n)
{
	struct bus *port = get_bus(n);
	if (!port)
		return;
	uint32_t failed = port->failed;
	if (failed) {
		port->failed = 0;
		report(port, failed == INT_NOACK ? "no answer" : "bus timeout");
	}
	rest_report(port);
	if (!port->xfer.busy || !timed_out(port))
		return;
	uint32_t flags = irq_save();
	/* Again: an interrupt may have ended it and started another. */
	if (port->xfer.busy && timed_out(port)) {
		/* A step that ended while interrupts were masked is not stuck. */
		if (rd(port, BSC_ISR) & INT_DONE) {
			service(port);
		} else {
			report(port, "timeout");
			recover(port);
			finish(port, -ETIMEDOUT);
		}
	}
	irq_restore(flags);
}

/* With interrupts masked the controller is served from here. */
static void pump(unsigned n, bool masked)
{
	if (masked && get_bus(n))
		service(&buses[n]);
	i2c_poll(n);
}

int i2c_xfer(unsigned n, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	volatile int result = 1;
	uint32_t flags = irq_save();
	irq_restore(flags);
	bool masked = flags & 0x80;
	uint32_t t0 = time_ms();
	int ret;
	/* A transfer started from an interrupt, on a bus another device
	 * shares, is waited for first. */
	while ((ret = i2c_start(n, addr, w, wn, r, rn, sync_done, (void *)&result)) == -EBUSY &&
	       time_ms() - t0 < BUSY_WAIT_MS)
		pump(n, masked);
	if (ret)
		return ret;
	while (result == 1)
		pump(n, masked);
	return result;
}
