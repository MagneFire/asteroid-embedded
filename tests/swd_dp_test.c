/* The SW-DP protocol against a made-up target clocked bit by bit: it
 * parses the host's requests off the line, answers with WAIT and FAULT
 * when told to, wraps TAR at 1 KiB as a Cortex-M's MEM-AP does, and
 * counts every bit driven by the wrong side. */
#include <stdio.h>
#include <string.h>
#include "lib/swd_dp.h"
#include "check.h"

#define MEM_BASE 0x10000000u
#define MEM_SIZE 0x4000u
#define DPIDR    0x2ba01477u

enum {
	IDLE,
	REQ,
	RESPOND,
	WDATA
};

static struct {
	/* Line state as the target sees it. */
	bool host_drives;
	unsigned state, ones, req_bits, wbits;
	uint32_t req;
	uint64_t wdata;
	/* Bits the target sends next, in order. */
	uint8_t q[64];
	unsigned qlen, qpos;
	bool reset_seen, pending_write;
	unsigned pending_reg;
	bool pending_ap;
	/* The DP and AP. */
	uint32_t ctrl, select, rdbuff, csw, tar, abort_writes;
	bool sticky, powered;
	/* Test controls and counters. */
	unsigned wait_next, line_resets, contention, bad_requests, trailing_zeros;
	bool wait_forever, bad_parity_next;
} t;

static uint32_t mem[MEM_SIZE / 4];
static uint32_t now, sleeps, sleep_max;

static uint32_t parity(uint32_t v)
{
	return (uint32_t)__builtin_parity(v);
}

static void queue(uint32_t bits, unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		t.q[t.qlen++] = (bits >> i) & 1;
}

/* An AP access, with the address the target would use. */
static bool ap_mem(uint32_t addr, uint32_t *v, bool write)
{
	if (addr < MEM_BASE || addr >= MEM_BASE + MEM_SIZE)
		return false;
	if (write)
		mem[(addr - MEM_BASE) / 4] = *v;
	else
		*v = mem[(addr - MEM_BASE) / 4];
	return true;
}

static void tar_inc(void)
{
	t.tar = (t.tar & ~0x3ffu) | ((t.tar + 4) & 0x3ffu);
}

/* The request is complete: work out the answer. */
static void request(void)
{
	uint32_t r = t.req;
	bool ap = r >> 1 & 1, rd = r >> 2 & 1;
	unsigned a = (r >> 3 & 3) * 4;
	if (!(r & 1) || (r >> 6 & 1) || !(r >> 7 & 1) || (r >> 5 & 1) != parity(r >> 1 & 0xf)) {
		/* The line held high and the switch from JTAG read as junk
		 * requests. */
		if (!t.reset_seen && r != 0xff)
			t.bad_requests++;
		t.state = IDLE;
		return;
	}
	t.qlen = t.qpos = 0;
	queue(1, 1); /* turnaround */
	bool dpidr = !ap && rd && a == 0, abort = !ap && !rd && a == 0, ctrl = !ap && a == 4;
	unsigned ack = 1;
	if (t.reset_seen && !dpidr)
		ack = 7; /* not answering until DPIDR is read */
	else if (t.wait_forever || (t.wait_next && t.wait_next--))
		ack = 2;
	else if (t.sticky && !dpidr && !abort && !(ctrl && rd))
		ack = 4;
	if (ack != 1) {
		queue(ack, 3);
		queue(1, 1);
		t.state = RESPOND;
		return;
	}
	queue(1, 3);
	if (!rd) {
		queue(1, 1);
		t.pending_ap = ap;
		t.pending_reg = a;
		t.pending_write = true;
		t.state = RESPOND;
		return;
	}
	uint32_t v = 0;
	if (dpidr) {
		v = DPIDR;
		t.reset_seen = false;
	} else if (!ap && a == 4) {
		v = t.ctrl | (t.ctrl & 0x50000000u) << 1 | (t.sticky ? 0x20u : 0);
	} else if (!ap && a == 0xc) {
		v = t.rdbuff;
	} else if (!ap) {
		v = 0;
	} else if (a == 0) {
		v = t.rdbuff;
		t.rdbuff = t.csw;
	} else if (a == 0xc) {
		v = t.rdbuff;
		if (!t.powered || !ap_mem(t.tar, &t.rdbuff, false))
			t.sticky = true;
		tar_inc();
	}
	queue(v, 32);
	queue(parity(v) ^ t.bad_parity_next, 1);
	t.bad_parity_next = false;
	queue(1, 1);
	t.state = RESPOND;
}

static void write_done(uint32_t v)
{
	unsigned a = t.pending_reg;
	if (!t.pending_ap) {
		if (a == 0) {
			t.abort_writes++;
			if (v & 0x4)
				t.sticky = false;
		} else if (a == 4) {
			t.ctrl = v;
			t.powered = (v & 0x50000000u) == 0x50000000u;
		} else if (a == 8)
			t.select = v;
	} else if (a == 0)
		t.csw = v;
	else if (a == 4)
		t.tar = v;
	else if (a == 0xc) {
		if (!t.powered || !ap_mem(t.tar, &v, true))
			t.sticky = true;
		tar_inc();
	}
}

static void host_bit(unsigned b)
{
	t.ones = b ? t.ones + 1 : 0;
	t.trailing_zeros = b ? 0 : t.trailing_zeros + 1;
	if (t.ones == 50) {
		t.line_resets++;
		t.reset_seen = true;
		t.state = IDLE;
		t.pending_write = false;
	}
	if (t.state == RESPOND) {
		/* The host took the line back early: whatever was left is
		 * dropped. */
		t.state = t.pending_write ? WDATA : IDLE;
		t.wbits = 0;
		t.wdata = 0;
	}
	if (t.state == WDATA) {
		t.wdata |= (uint64_t)b << t.wbits++;
		if (t.wbits == 33) {
			uint32_t v = (uint32_t)t.wdata;
			if ((t.wdata >> 32 & 1) == parity(v))
				write_done(v);
			t.pending_write = false;
			t.state = IDLE;
		}
		return;
	}
	if (t.ones >= 50)
		return;
	if (t.state == IDLE) {
		if (b) {
			t.state = REQ;
			t.req = 1;
			t.req_bits = 1;
		}
		return;
	}
	if (t.state == REQ) {
		t.req |= (uint32_t)b << t.req_bits++;
		if (t.req_bits == 8)
			request();
	}
}

static void pin_out(void *ctx, uint32_t bits, unsigned n)
{
	CHECK(n >= 1 && n <= 32);
	if (!t.host_drives)
		t.contention++;
	for (unsigned i = 0; i < n; i++)
		host_bit(bits >> i & 1);
}

static uint32_t pin_in(void *ctx, unsigned n)
{
	CHECK(n >= 1 && n <= 32);
	if (t.host_drives)
		t.contention++;
	uint32_t v = 0;
	for (unsigned i = 0; i < n; i++) {
		unsigned b = 1;
		if (t.state == RESPOND && t.qpos < t.qlen)
			b = t.q[t.qpos++];
		v |= (uint32_t)b << i;
	}
	if (t.state == RESPOND && t.qpos == t.qlen && !t.pending_write)
		t.state = IDLE;
	return v;
}

static void pin_drive(void *ctx, bool on)
{
	t.host_drives = on;
}

static uint32_t now_us(void *ctx)
{
	return now;
}

static void sleep_us(void *ctx, uint32_t us)
{
	sleeps++;
	if (us > sleep_max)
		sleep_max = us;
	now += us;
}

static const struct swd_pins pins = { .out = pin_out,
				      .in = pin_in,
				      .drive = pin_drive,
				      .now_us = now_us,
				      .sleep_us = sleep_us };

int main(void)
{
	struct swd_dp d = { 0 };
	for (unsigned i = 0; i < MEM_SIZE / 4; i++)
		mem[i] = i * 0x01010101u ^ 0xa5a5a5a5u;

	CHECK(swd_dp_connect(&d, &pins) == 0);
	CHECK(d.dpidr == DPIDR && t.powered && t.csw == 0x23000052u && t.abort_writes == 1);
	CHECK(t.line_resets == 2 && t.contention == 0 && t.bad_requests == 0);

	uint32_t v = 0;
	CHECK(swd_dp_read(&d, MEM_BASE + 8, &v) == 0 && v == mem[2]);
	CHECK(swd_dp_write(&d, MEM_BASE + 12, 0x12345678u) == 0 && mem[3] == 0x12345678u);

	/* Blocks across 1 KiB boundaries, where TAR wraps. */
	static uint32_t buf[1024], want[1024];
	memcpy(want, mem + 0xf0, sizeof want);
	CHECK(swd_dp_read_block(&d, MEM_BASE + 0x3c0, buf, 1024) == 0);
	CHECK(!memcmp(buf, want, sizeof buf));
	for (unsigned i = 0; i < 700; i++)
		buf[i] = 0xc0de0000u + i;
	CHECK(swd_dp_write_block(&d, MEM_BASE + 0x7f8, buf, 700) == 0);
	CHECK(!memcmp(mem + 0x1fe, buf, 700 * 4) &&
	      mem[0x1fd] == (0x1fdu * 0x01010101u ^ 0xa5a5a5a5u));
	CHECK(t.contention == 0 && t.bad_requests == 0 && t.trailing_zeros >= 8);

	/* WAIT is tried again with a growing pause, never with a line
	 * reset. */
	/* Long blocks give the caller a turn between their parts. */
	CHECK(sleeps >= 3 && sleep_max == 0);
	sleeps = 0;
	unsigned resets = t.line_resets;
	t.wait_next = 12;
	CHECK(swd_dp_read(&d, MEM_BASE, &v) == 0 && v == mem[0]);
	CHECK(t.line_resets == resets && d.waits == 12 && sleeps == 12);
	t.wait_forever = true;
	sleeps = 0;
	uint32_t t0 = now;
	CHECK(swd_dp_read_block(&d, MEM_BASE, buf, 64) == SWD_DP_WAIT);
	CHECK(now - t0 > SWD_DP_WAIT_US && now - t0 < SWD_DP_WAIT_US + 40000);
	CHECK(sleep_max == 20000 && t.line_resets == resets);
	t.wait_forever = false;
	d.wait_us = 50000;
	t.wait_forever = true;
	t0 = now;
	CHECK(swd_dp_write(&d, MEM_BASE, 1) == SWD_DP_WAIT && now - t0 < 100000);
	t.wait_forever = false;
	CHECK(swd_dp_read(&d, MEM_BASE + 4, &v) == 0 && v == mem[1]);

	/* A fault is cleared and reported, on the access itself or the
	 * flush after a write. */
	CHECK(swd_dp_read(&d, 0x0000c000u, &v) == SWD_DP_FAULT && !t.sticky);
	CHECK(swd_dp_write(&d, 0x0000c000u, 1) == SWD_DP_FAULT && !t.sticky);
	CHECK(swd_dp_write_block(&d, MEM_BASE + MEM_SIZE - 8, buf, 3) == SWD_DP_FAULT);
	CHECK(mem[MEM_SIZE / 4 - 1] == buf[1] && d.faults == 3);
	CHECK(swd_dp_read(&d, MEM_BASE + 4, &v) == 0 && v == mem[1]);

	/* A bad answer resynchronises the line before the next access. */
	resets = t.line_resets;
	t.bad_parity_next = true;
	CHECK(swd_dp_read(&d, MEM_BASE + 4, &v) == SWD_DP_LINK);
	CHECK(swd_dp_read(&d, MEM_BASE + 4, &v) == 0 && v == mem[1]);
	CHECK(t.line_resets == resets + 2 && d.errors == 1);

	/* A reset of the chip takes the port down with its power requests:
	 * they are asked for again when the line is set up again. */
	t.reset_seen = true;
	t.powered = false;
	t.ctrl = 0;
	CHECK(swd_dp_read(&d, MEM_BASE + 4, &v) == SWD_DP_LINK);
	CHECK(swd_dp_read(&d, MEM_BASE + 4, &v) == 0 && v == mem[1]);
	CHECK(t.powered && !t.sticky && d.errors == 2);

	/* Only whole words: an address off a word is refused unsent. */
	resets = t.line_resets;
	uint32_t m0 = mem[0];
	buf[0] = buf[1] = ~m0;
	CHECK(swd_dp_read(&d, MEM_BASE + 2, &v) == SWD_DP_ALIGN);
	CHECK(swd_dp_write_block(&d, MEM_BASE + 1, buf, 2) == SWD_DP_ALIGN);
	CHECK(mem[0] == m0 && t.line_resets == resets);

	/* Disconnecting drops the power requests and leaves the line idle. */
	swd_dp_disconnect(&d);
	CHECK(!t.powered && (t.ctrl & 0x50000000u) == 0 && t.trailing_zeros >= 8);
	CHECK(swd_dp_read(&d, MEM_BASE, &v) == SWD_DP_LINK);

	/* Even with the line lost before it. */
	CHECK(swd_dp_connect(&d, &pins) == 0 && t.powered);
	t.bad_parity_next = true;
	CHECK(swd_dp_read(&d, MEM_BASE + 4, &v) == SWD_DP_LINK);
	swd_dp_disconnect(&d);
	CHECK(!t.powered && (t.ctrl & 0x50000000u) == 0);

	/* Through a swd_link for swd.c. */
	CHECK(swd_dp_connect(&d, &pins) == 0);
	struct swd_link l;
	swd_dp_link(&d, &l);
	CHECK(swd_read(&l, MEM_BASE + 16, &v) == 0 && v == mem[4]);
	CHECK(swd_read_block(&l, MEM_BASE + 0x100, buf, 300) == 0 &&
	      !memcmp(buf, mem + 0x40, 300 * 4));
	l.end(l.ctx);
	CHECK(!t.powered);
	CHECK(t.contention == 0 && t.bad_requests == 0);

	printf("%s\n", failures ? "swd_dp_test: FAILED" : "swd_dp_test: ok");
	return failures ? 1 : 0;
}
