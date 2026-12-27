/* The AP's half of the shared memory the modem talks through, laid out
 * as the vendor's IPC library has it: a control block, then pools of
 * buffers each side allocates for itself, the AP from the bottom and the
 * CP from the top. A buffer goes by its offset through the receiver's
 * send ring, and back to its owner through the owner's free ring. The
 * CP is rung through a software interrupt in its interrupt controller,
 * and rings the AP on IRQ 199. */
#include <stddef.h>
#include <string.h>
#include "asteroid.h"
#include "sched.h"

#define SM_INITIALISED 0x12345678u
#define SM_CONFIGURED  0x12344321u
#define SM_VERSION     0xabcd0002u

#define CPU_CP   1u
#define CPU_AP   2u
#define CP       0
#define AP       1
#define FIFO_LEN 2048u
#define EP_COUNT 25

#define EP_CAPI2_CP     2u
#define PROP_AP_VERSION 6
#define RPC_VERSION     0x00010001u

#define POOL_BUFS 16u
#define POOL_DATA 2048u

#define BUF_FREE 0u
#define BUF_SENT 2u

#define BINTC_BASE              0x3a050000u
#define BINTC_ISWIR1_CLR        (BINTC_BASE + 0x34u)
#define BINTC_IMR0_8_SET        (BINTC_BASE + 0x144u)
#define BINTC_IMR0_13_SET       (BINTC_BASE + 0x1e4u)
#define A2C_BIT                 BIT(11)
#define C2A_BIT                 BIT(23)
#define CHIPREG_MDM_SW_INTR_SET (CHIPREG_BASE + 0x78u)
#define CHIPREG_MDM_SW_INTR_SEL (CHIPREG_BASE + 0x80u)
#define IRQ_IPC_C2A             199u

#define WAIT_MS 10000u

struct sm_fifo {
	uint32_t read, write, count, high;
	uint32_t buf[FIFO_LEN];
};

struct sm_ep {
	uint32_t cpu, deliver, flow, max_header;
};

struct sm_ctl {
	uint32_t power[6];
	uint32_t init[2];
	uint32_t crash_code, crash_dump;
	uint32_t allocated[2], buffers[2];

	struct {
		struct sm_fifo send, free;
	} fifos[2];
	struct sm_ep endpoints[EP_COUNT];
	uint32_t first_pool, last_pool;
	uint32_t persistent[0x4800];
	uint32_t unused[224];
	uint32_t sleep_time[4][2];
	uint32_t irq_time[2][4][3];
	uint32_t props[64];
	uint32_t irq_counts[2][2];
	uint32_t version[2];
	uint32_t reserved[8];
	uint32_t size;
};

struct sm_q {
	uint32_t next, prev, item;
};

struct sm_pool {
	uint32_t cpu;
	struct sm_q free_q, alloc_q;
	uint32_t src_ep, dst_ep, flow_state, flow_pending, next_pool, max_data, max_header;
	uint32_t flow_start, flow_stop, user, free_buffers, max_buffers, low_water, free_fn;
	uint32_t allocations, failures, flow_starts, flow_stops, bytes_sent, empty_event, lock;
};

struct sm_buf {
	struct sm_q link;
	uint32_t pool, data_start, data_offset, data_size, header_size, id, user, status;
	uint32_t t_free, t_send, t_alloc, local;
};

_Static_assert(offsetof(struct sm_ctl, fifos) == 0x38, "IPC fifos");
_Static_assert(offsetof(struct sm_ctl, endpoints) == 0x8078, "IPC endpoints");
_Static_assert(offsetof(struct sm_ctl, props) == 0x1a610, "IPC properties");
_Static_assert(sizeof(struct sm_ctl) == 0x1a74c, "IPC control block");
_Static_assert(sizeof(struct sm_pool) == 112, "IPC pool");
_Static_assert(sizeof(struct sm_buf) == 60, "IPC buffer");

static volatile struct sm_ctl *const shared = (volatile struct sm_ctl *)IPC_BASE;

static enum {
	IPC_OFF,
	IPC_WAITING,
	IPC_UP,
	IPC_FAILED
} phase;

static const char *const phase_names[] = { "off", "waiting", "up", "failed" };
static uint32_t t_start, irqs, rx_count, lost, unmasks;
static bool crash_logged, irq_masked;
static uint32_t pool, buf_size, busy;
static ipc_receiver receiver;

static bool wait_run(uint32_t now);
static bool rx_run(uint32_t now);
static struct sched_task wait_task = { .name = "ipc wait", .run = wait_run };
static struct sched_task rx_task = { .name = "ipc rx", .run = rx_run, .lazy = true };

static volatile void *at(uint32_t off)
{
	return (volatile uint8_t *)IPC_BASE + off;
}

static bool in_sm(uint32_t off, uint32_t len)
{
	return off >= sizeof(struct sm_ctl) && off < IPC_SIZE && len <= IPC_SIZE - off;
}

static void raise_cp(void)
{
	shared->irq_counts[AP][0]++;
	dsb();
	writel(readl(CHIPREG_MDM_SW_INTR_SEL) | A2C_BIT, CHIPREG_MDM_SW_INTR_SEL);
	writel(A2C_BIT, CHIPREG_MDM_SW_INTR_SET);
}

/* The other side is rung only when it had read everything before. */
static void fifo_put(volatile struct sm_fifo *f, uint32_t buf)
{
	uint32_t w = f->write;
	f->buf[w] = buf;
	dmb();
	f->write = (w + 1) % FIFO_LEN;
	f->count++;
	uint32_t n = (f->write - f->read) % FIFO_LEN;
	if (n > f->high)
		f->high = n;
	dsb();
	if (f->read == w)
		raise_cp();
}

static uint32_t fifo_get(volatile struct sm_fifo *f)
{
	uint32_t r = f->read;
	if (r == f->write || r >= FIFO_LEN)
		return 0;
	dmb();
	uint32_t buf = f->buf[r];
	f->read = (r + 1) % FIFO_LEN;
	return buf;
}

static void q_init(uint32_t q, uint32_t item)
{
	volatile struct sm_q *p = at(q);
	p->next = q;
	p->prev = q;
	p->item = item;
}

static void q_add_back(uint32_t entry, uint32_t q)
{
	volatile struct sm_q *e = at(entry), *head = at(q);
	volatile struct sm_q *last = at(head->prev);
	e->next = q;
	e->prev = head->prev;
	last->next = entry;
	head->prev = entry;
}

static void buf_reset(volatile struct sm_buf *b, uint32_t header)
{
	b->header_size = 0;
	b->data_size = 0;
	b->user = 0;
	b->data_offset = b->data_start + header;
}

/* One pool for CAPI2 commands, the smallest the vendor has. */
static bool pool_create(void)
{
	volatile struct sm_ep *cp = &shared->endpoints[EP_CAPI2_CP];
	uint32_t header = (cp->max_header + 3) & ~3u;
	if (cp->cpu != CPU_CP || header > 256) {
		log_printf("modem: no CP CAPI2 endpoint, cpu %lu header %lu\n", cp->cpu,
			   cp->max_header);
		return false;
	}
	buf_size = sizeof(struct sm_buf) + header + POOL_DATA;
	uint32_t size = sizeof(struct sm_pool) + buf_size * POOL_BUFS;
	uint32_t p = shared->allocated[AP];
	if (shared->allocated[CP] < p || shared->allocated[CP] - p < size) {
		log_printf("modem: no room for a pool, %lx..%lx\n", p, shared->allocated[CP]);
		return false;
	}
	shared->allocated[AP] = p + size;
	shared->buffers[AP] += POOL_BUFS;

	volatile struct sm_pool *pp = at(p);
	memset((void *)pp, 0, sizeof *pp);
	pp->cpu = CPU_AP;
	pp->src_ep = EP_CAPI2_AP;
	pp->dst_ep = EP_CAPI2_CP;
	pp->max_data = POOL_DATA;
	pp->max_header = header;
	pp->flow_start = 1;
	pp->free_buffers = POOL_BUFS;
	pp->max_buffers = POOL_BUFS;
	pp->low_water = POOL_BUFS;
	q_init(p + offsetof(struct sm_pool, free_q), p);
	q_init(p + offsetof(struct sm_pool, alloc_q), p);
	uint32_t b = p + sizeof(struct sm_pool);
	for (uint32_t id = 0; id < POOL_BUFS; id++, b += buf_size) {
		volatile struct sm_buf *bp = at(b);
		memset((void *)bp, 0, sizeof *bp);
		q_add_back(b, p + offsetof(struct sm_pool, free_q));
		bp->pool = p;
		bp->data_start = b + sizeof(struct sm_buf);
		bp->link.item = b;
		bp->id = id;
		buf_reset(bp, header);
	}
	if (!shared->first_pool)
		shared->first_pool = p;
	if (shared->last_pool)
		((volatile struct sm_pool *)at(shared->last_pool))->next_pool = p;
	shared->last_pool = p;
	pool = p;
	return true;
}

static void c2a_irq(void)
{
	if (modem_island_is_on()) {
		writel(C2A_BIT, BINTC_ISWIR1_CLR);
	} else {
		irq_mask(IRQ_IPC_C2A);
		irq_masked = true;
	}
	shared->irq_counts[AP][1]++;
	irqs++;
	sched_post(&rx_task);
}

static void fail(const char *why)
{
	log_printf("modem: IPC %s, cp init %08lx version %08lx crash %lx dump %lx\n", why,
		   shared->init[CP], shared->version[CP], shared->crash_code, shared->crash_dump);
	phase = IPC_FAILED;
}

/* The CP published its half: check it is the layout this code knows,
 * then do the AP's as the vendor's ipcs_init does. */
static void up(uint32_t now)
{
	static const struct {
		uint8_t id, header;
	} eps[] = { { 1, 4 }, { 4, 4 + 168 }, { 5, 4 }, { 7, 4 }, { 10, 4 }, { 13, 4 }, { 15, 4 } };

	if (shared->version[CP] != SM_VERSION || shared->allocated[AP] != sizeof(struct sm_ctl) ||
	    shared->size != IPC_SIZE) {
		fail("layout not known");
		return;
	}
	if (!modem_island_is_on()) {
		fail("island off");
		return;
	}
	log_printf("modem: CP IPC up after %lu ms, crash %lx, CP pools from %lx, first %lx\n",
		   now - t_start, shared->crash_code, shared->allocated[CP], shared->first_pool);
	writel(A2C_BIT, BINTC_IMR0_13_SET);
	writel(A2C_BIT, BINTC_IMR0_8_SET);
	writel(readl(CHIPREG_MDM_SW_INTR_SEL) | A2C_BIT, CHIPREG_MDM_SW_INTR_SEL);

	shared->crash_code = 0;
	shared->crash_dump = 0;
	shared->buffers[AP] = 0;
	memset((void *)&shared->fifos[AP], 0, sizeof shared->fifos[AP]);
	shared->version[AP] = SM_VERSION;
	shared->irq_counts[AP][0] = 0;
	shared->irq_counts[AP][1] = 0;
	dmb();
	shared->init[AP] = SM_INITIALISED;

	for (unsigned i = 0; i < ARRAY_SIZE(eps); i++) {
		volatile struct sm_ep *ep = &shared->endpoints[eps[i].id];
		ep->cpu = CPU_AP;
		ep->deliver = 0;
		ep->flow = 0;
		ep->max_header = eps[i].header;
	}
	shared->props[PROP_AP_VERSION] = RPC_VERSION;
	if (!pool_create()) {
		fail("pool not made");
		return;
	}
	irq_attach(IRQ_IPC_C2A, c2a_irq);
	dmb();
	shared->init[AP] = SM_CONFIGURED;
	phase = IPC_UP;
	raise_cp();
	sched_post(&rx_task);
}

static bool wait_run(uint32_t now)
{
	if (phase != IPC_WAITING)
		return false;
	if (shared->init[CP] == SM_CONFIGURED) {
		up(now);
		return false;
	}
	if (shared->crash_code) {
		fail("CP crashed");
		return false;
	}
	if (now - t_start >= WAIT_MS) {
		fail("not up");
		return false;
	}
	sched_after(&wait_task, now, 50);
	return false;
}

static void give_back(uint32_t buf)
{
	uint32_t off = buf - pool - sizeof(struct sm_pool), id = off / buf_size;
	if (buf < pool + sizeof(struct sm_pool) || off % buf_size || id >= POOL_BUFS) {
		log_printf("modem: freed buffer %lx not ours\n", buf);
		return;
	}
	volatile struct sm_buf *b = at(buf);
	volatile struct sm_pool *p = at(pool);
	b->status = BUF_FREE;
	buf_reset(b, p->max_header);
	if (busy & BIT(id)) {
		busy &= ~BIT(id);
		p->free_buffers++;
	}
}

static void deliver(uint32_t buf)
{
	volatile struct sm_buf *b = at(buf);
	if (!in_sm(buf, sizeof *b) || b->link.item != buf ||
	    !in_sm(b->pool, sizeof(struct sm_pool)) || !in_sm(b->data_offset, b->data_size) ||
	    b->header_size > b->data_offset) {
		log_printf("modem: bad buffer %lx\n", buf);
		lost++;
		return;
	}
	volatile struct sm_pool *p = at(b->pool);
	rx_count++;
	if (receiver)
		receiver(p->dst_ep, at(b->data_offset), b->data_size);
	b->status = BUF_FREE;
	if (p->cpu == CPU_AP)
		give_back(buf);
	else if (p->cpu == CPU_CP)
		fifo_put(&shared->fifos[CP].free, buf);
	else
		lost++;
}

static bool rx_run(uint32_t now)
{
	if (phase != IPC_UP)
		return false;
	if (shared->crash_code) {
		if (!crash_logged) {
			crash_logged = true;
			log_printf("modem: CP crashed, code %lu dump %lx\n", shared->crash_code,
				   shared->crash_dump);
			ipc_crash_print(0, log_printf);
			modem_crash_park();
		}
		return false;
	}
	if (irq_masked && modem_island_is_on()) {
		irq_masked = false;
		writel(C2A_BIT, BINTC_ISWIR1_CLR);
		irq_unmask(IRQ_IPC_C2A);
		unmasks++;
	}
	uint32_t buf;
	for (unsigned n = 0; n < FIFO_LEN && (buf = fifo_get(&shared->fifos[AP].send)); n++)
		deliver(buf);
	for (unsigned n = 0; n < FIFO_LEN && (buf = fifo_get(&shared->fifos[AP].free)); n++)
		give_back(buf);
	sched_after(&rx_task, now, 1000);
	return false;
}

void ipc_start(void)
{
	if (phase != IPC_OFF || !sched_add(&wait_task) || !sched_add(&rx_task))
		return;
	phase = IPC_WAITING;
	t_start = time_ms();
	sched_after(&wait_task, t_start, 50);
}

void ipc_stop(void)
{
	irq_mask(IRQ_IPC_C2A);
	irq_masked = true;
	sched_cancel(&wait_task);
	sched_cancel(&rx_task);
	phase = IPC_OFF;
}

void ipc_set_receiver(ipc_receiver fn)
{
	receiver = fn;
}

static bool ipc_ready(void)
{
	return phase == IPC_UP && !shared->crash_code;
}

bool ipc_send(const uint8_t header[4], const void *data, uint32_t len)
{
	if (!ipc_ready() || len > POOL_DATA)
		return false;
	uint32_t id = 0;
	while (id < POOL_BUFS && busy & BIT(id))
		id++;
	volatile struct sm_pool *p = at(pool);
	if (id == POOL_BUFS || p->max_header < 4) {
		p->failures++;
		return false;
	}
	uint32_t buf = pool + sizeof(struct sm_pool) + id * buf_size;
	volatile struct sm_buf *b = at(buf);
	busy |= BIT(id);
	p->free_buffers--;
	p->allocations++;
	b->header_size = 4;
	memcpy((void *)at(b->data_offset - 4), header, 4);
	memcpy((void *)at(b->data_offset), data, len);
	b->data_size = len;
	b->status = BUF_SENT;
	p->bytes_sent += len + 4;
	fifo_put(&shared->fifos[CP].send, buf);
	return true;
}

void ipc_crash_print(uint32_t at, say_fn say)
{
	if (!at)
		at = shared->crash_dump;
	if (!at) {
		say("modem: no crash summary, crash code %lu\n", shared->crash_code);
		return;
	}
	cp_crash_print(at, say);
	say("modem: crash pi state %08lx, event 109 %08lx, voltage %08lx\n",
	    readl(PWRMGR_PI_DEFAULT_STATE), readl(PWRMGR_EVENT(EV_MODEM_VREQ)),
	    readl(PWRMGR_PI_VOLTAGE_ACTUAL));
}

void ipc_status(say_fn say)
{
	if (phase == IPC_OFF) {
		say("ipc off\n");
		return;
	}
	volatile struct sm_fifo *to = &shared->fifos[CP].send, *from = &shared->fifos[AP].send;
	volatile struct sm_fifo *back = &shared->fifos[AP].free;
	say("ipc %s, cp %08lx version %08lx crash %lx, ap %08lx, buffers out %lx\n"
	    "to cp %lu/%lu, from cp %lu/%lu, back %lu/%lu, cp irqs %lu raised %lu, rx %lu, lost "
	    "%lu, irq %s, unmasked %lu\n",
	    phase_names[phase], shared->init[CP], shared->version[CP], shared->crash_code,
	    shared->init[AP], busy, to->read, to->write, from->read, from->write, back->read,
	    back->write, irqs, shared->irq_counts[AP][0], rx_count, lost,
	    irq_masked ? "masked" : "on", unmasks);
}
