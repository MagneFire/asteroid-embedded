/* SWD as ADIv5 has it. A transfer is an 8-bit request from the host, a
 * turnaround, a 3-bit acknowledge from the target and then 32 bits of
 * data and their parity in either direction. Reads through the MEM-AP
 * are posted: each gives the result of the read before it, and RDBUFF
 * the last one. A sleeping target answers WAIT until it can take the
 * access, which is tried again for as long as one call may take; the
 * line is never reset for it, nor is the target. */
#include <string.h>
#include "swd_dp.h"

#define ACK_OK    1u
#define ACK_WAIT  2u
#define ACK_FAULT 4u

#define DP_DPIDR  0x0u
#define DP_ABORT  0x0u
#define DP_CTRL   0x4u
#define DP_SELECT 0x8u
#define DP_RDBUFF 0xcu
#define AP_CSW    0x00u
#define AP_TAR    0x04u
#define AP_DRW    0x0cu

#define ABORT_CLEAR  0x1eu /* STKCMPCLR, STKERRCLR, WDERRCLR, ORUNERRCLR */
#define CDBGPWRUPREQ (1u << 28)
#define CDBGPWRUPACK (1u << 29)
#define CSYSPWRUPREQ (1u << 30)
#define CSYSPWRUPACK (1u << 31)
#define CSW_WORD_INC 0x23000052u /* as the vendor's driver: 32 bits, incremented */
/* The MEM-AP only increments the low ten bits of TAR. */
#define TAR_WRAP      0x400u
#define IDLE_CLOCKS   8
#define WAIT_FIRST_US 10u
#define WAIT_MAX_US   20000u

static unsigned parity(uint32_t v)
{
	v ^= v >> 16;
	v ^= v >> 8;
	v ^= v >> 4;
	v ^= v >> 2;
	v ^= v >> 1;
	return v & 1;
}

/* One transfer, without retries: the acknowledge, or 0 for one that
 * made no sense. */
static unsigned xfer_once(struct swd_dp *d, bool ap, bool rd, uint32_t reg, uint32_t *v)
{
	const struct swd_pins *p = d->pins;
	uint32_t a = (reg >> 2) & 3, req = 1u | (uint32_t)ap << 1 | (uint32_t)rd << 2 | a << 3 |
					   parity((uint32_t)ap | (uint32_t)rd << 1 | a << 2) << 5 |
					   1u << 7;
	p->out(p->ctx, req, 8);
	p->drive(p->ctx, false);
	uint32_t ack = p->in(p->ctx, 4) >> 1;
	if (ack == ACK_OK && rd) {
		uint32_t data = p->in(p->ctx, 32), par = p->in(p->ctx, 2) & 1;
		p->drive(p->ctx, true);
		if (par != parity(data))
			return 0;
		*v = data;
		return ACK_OK;
	}
	p->in(p->ctx, 1);
	p->drive(p->ctx, true);
	if (ack == ACK_OK) {
		p->out(p->ctx, *v, 32);
		p->out(p->ctx, parity(*v), 1);
	}
	return ack == ACK_OK || ack == ACK_WAIT || ack == ACK_FAULT ? ack : 0;
}

static void idle(struct swd_dp *d)
{
	d->pins->out(d->pins->ctx, 0, IDLE_CLOCKS);
}

static int xfer(struct swd_dp *d, bool ap, bool rd, uint32_t reg, uint32_t *v)
{
	uint32_t backoff = WAIT_FIRST_US;
	for (;;) {
		unsigned ack = xfer_once(d, ap, rd, reg, v);
		if (ack == ACK_OK)
			return 0;
		if (ack == ACK_FAULT) {
			uint32_t clear = ABORT_CLEAR;
			d->faults++;
			xfer_once(d, false, false, DP_ABORT, &clear);
			return SWD_DP_FAULT;
		}
		if (ack != ACK_WAIT) {
			d->errors++;
			d->resync = true;
			idle(d);
			return SWD_DP_LINK;
		}
		d->waits++;
		if (d->pins->now_us(d->pins->ctx) - d->start_us > d->wait_us)
			return SWD_DP_WAIT;
		idle(d);
		d->pins->sleep_us(d->pins->ctx, backoff);
		if (backoff < WAIT_MAX_US)
			backoff = backoff * 2 < WAIT_MAX_US ? backoff * 2 : WAIT_MAX_US;
	}
}

static int dp_read(struct swd_dp *d, uint32_t reg, uint32_t *v)
{
	return xfer(d, false, true, reg, v);
}

static int dp_write(struct swd_dp *d, uint32_t reg, uint32_t v)
{
	return xfer(d, false, false, reg, &v);
}

static int ap_write(struct swd_dp *d, uint32_t reg, uint32_t v)
{
	return xfer(d, true, false, reg, &v);
}

static void line_reset(struct swd_dp *d)
{
	const struct swd_pins *p = d->pins;
	p->drive(p->ctx, true);
	p->out(p->ctx, ~0u, 32);
	p->out(p->ctx, ~0u, 24);
}

/* The line reset and the switch from JTAG, then the reads and writes
 * that make the port usable again after it: DPIDR first, then the
 * sticky errors cleared. A reset of the chip can clear the power
 * requests: power_up asks for them again before the link is used. */
static int attach(struct swd_dp *d)
{
	line_reset(d);
	d->pins->out(d->pins->ctx, 0xe79eu, 16);
	line_reset(d);
	idle(d);
	d->select = d->csw = ~0u;
	d->resync = false;
	int ret = dp_read(d, DP_DPIDR, &d->dpidr);
	if (!ret)
		ret = dp_write(d, DP_ABORT, ABORT_CLEAR);
	if (!ret)
		ret = dp_write(d, DP_SELECT, 0);
	if (!ret)
		d->select = 0;
	return ret;
}

static int power_up(struct swd_dp *d)
{
	const uint32_t ack = CDBGPWRUPACK | CSYSPWRUPACK;
	int ret = dp_write(d, DP_CTRL, CDBGPWRUPREQ | CSYSPWRUPREQ);
	for (int i = 0; !ret; i++) {
		uint32_t v;
		if ((ret = dp_read(d, DP_CTRL, &v)) || (v & ack) == ack)
			break;
		if (i == 100)
			return SWD_DP_LINK;
		d->pins->sleep_us(d->pins->ctx, 1000);
	}
	return ret;
}

static int begin(struct swd_dp *d)
{
	d->start_us = d->pins->now_us(d->pins->ctx);
	if (!d->up)
		return SWD_DP_LINK;
	if (d->resync) {
		int ret = attach(d);
		if (!ret)
			ret = power_up(d);
		if (ret)
			return ret;
	}
	if (d->csw != CSW_WORD_INC) {
		int ret = ap_write(d, AP_CSW, CSW_WORD_INC);
		if (ret)
			return ret;
		d->csw = CSW_WORD_INC;
	}
	return 0;
}

static int end(struct swd_dp *d, int r)
{
	idle(d);
	return r;
}

int swd_dp_connect(struct swd_dp *d, const struct swd_pins *p)
{
	uint32_t wait_us = d->wait_us ? d->wait_us : SWD_DP_WAIT_US;
	memset(d, 0, sizeof *d);
	d->pins = p;
	d->wait_us = wait_us;
	d->start_us = p->now_us(p->ctx);
	int ret = attach(d);
	if (!ret)
		ret = power_up(d);
	d->up = !ret;
	if (!ret)
		ret = begin(d);
	return end(d, ret);
}

void swd_dp_disconnect(struct swd_dp *d)
{
	if (!d->pins)
		return;
	d->start_us = d->pins->now_us(d->pins->ctx);
	if (!d->resync || !attach(d))
		dp_write(d, DP_CTRL, 0);
	d->up = false;
	idle(d);
}

/* Words from addr up to the next TAR wrap, at most n. */
static uint32_t run_len(uint32_t addr, uint32_t n)
{
	uint32_t room = (TAR_WRAP - (addr & (TAR_WRAP - 1))) / 4;
	return n < room ? n : room;
}

static int read_run(struct swd_dp *d, uint32_t addr, uint32_t *buf, uint32_t n)
{
	uint32_t v;
	int ret = ap_write(d, AP_TAR, addr);
	if (!ret)
		ret = xfer(d, true, true, AP_DRW, &v);
	for (uint32_t i = 1; !ret && i < n; i++)
		ret = xfer(d, true, true, AP_DRW, &buf[i - 1]);
	if (!ret)
		ret = dp_read(d, DP_RDBUFF, &buf[n - 1]);
	return ret;
}

/* A write is only known to have landed once a later access is
 * acknowledged: RDBUFF waits for it and faults if it failed. */
static int write_run(struct swd_dp *d, uint32_t addr, const uint32_t *buf, uint32_t n)
{
	uint32_t v;
	int ret = ap_write(d, AP_TAR, addr);
	for (uint32_t i = 0; !ret && i < n; i++)
		ret = ap_write(d, AP_DRW, buf[i]);
	if (!ret)
		ret = dp_read(d, DP_RDBUFF, &v);
	return ret;
}

int swd_dp_read_block(struct swd_dp *d, uint32_t addr, uint32_t *buf, uint32_t words)
{
	if (addr & 3)
		return SWD_DP_ALIGN;
	int ret = begin(d);
	while (!ret && words) {
		uint32_t n = run_len(addr, words);
		ret = read_run(d, addr, buf, n);
		addr += 4 * n;
		buf += n;
		words -= n;
		if (!ret && words)
			d->pins->sleep_us(d->pins->ctx, 0);
	}
	return end(d, ret);
}

int swd_dp_write_block(struct swd_dp *d, uint32_t addr, const uint32_t *buf, uint32_t words)
{
	if (addr & 3)
		return SWD_DP_ALIGN;
	int ret = begin(d);
	while (!ret && words) {
		uint32_t n = run_len(addr, words);
		ret = write_run(d, addr, buf, n);
		addr += 4 * n;
		buf += n;
		words -= n;
		if (!ret && words)
			d->pins->sleep_us(d->pins->ctx, 0);
	}
	return end(d, ret);
}

int swd_dp_read(struct swd_dp *d, uint32_t addr, uint32_t *v)
{
	return swd_dp_read_block(d, addr, v, 1);
}

int swd_dp_write(struct swd_dp *d, uint32_t addr, uint32_t v)
{
	return swd_dp_write_block(d, addr, &v, 1);
}

static int link_read(void *ctx, uint32_t addr, uint32_t *val)
{
	return swd_dp_read(ctx, addr, val);
}

static int link_write(void *ctx, uint32_t addr, uint32_t val)
{
	return swd_dp_write(ctx, addr, val);
}

static void link_sleep(void *ctx, uint32_t us)
{
	struct swd_dp *d = ctx;
	d->pins->sleep_us(d->pins->ctx, us);
}

static int link_read_block(void *ctx, uint32_t addr, void *buf, uint32_t n)
{
	if ((addr | n) & 3 || ((uintptr_t)buf & 3))
		return SWD_DP_ALIGN;
	return swd_dp_read_block(ctx, addr, buf, n / 4);
}

static int link_write_block(void *ctx, uint32_t addr, const void *buf, uint32_t n)
{
	if ((addr | n) & 3 || ((uintptr_t)buf & 3))
		return SWD_DP_ALIGN;
	return swd_dp_write_block(ctx, addr, buf, n / 4);
}

static void link_end(void *ctx)
{
	swd_dp_disconnect(ctx);
}

static uint32_t link_now(void *ctx)
{
	struct swd_dp *d = ctx;
	return d->pins->now_us(d->pins->ctx);
}

void swd_dp_link(struct swd_dp *d, struct swd_link *l)
{
	*l = (struct swd_link){ .read = link_read,
				.write = link_write,
				.sleep_us = link_sleep,
				.ctx = d,
				.read_block = link_read_block,
				.write_block = link_write_block,
				.end = link_end,
				.now_us = link_now };
}
