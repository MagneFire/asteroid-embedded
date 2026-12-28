#include "posix.h"
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include "asteroid.h"
#include "board/board.h"
#include "usb/adb.h"
#include "usb/usb.h"
#include "sim.h"

static int listener = -1, conn = -1;
static uint8_t out[ADB_MAX_PAYLOAD + 64];
static uint32_t out_len, out_off, rx_bytes, tx_bytes;
static bool gone;

/* adb is reset later, from usb_poll: a send or a receive can fail in the
 * middle of adb's own calls, whose streams the reset would free. */
static void drop(void)
{
	if (conn >= 0) {
		close(conn);
		conn = -1;
		gone = true;
		log_printf("adb: host gone\n");
	}
	out_len = out_off = 0;
}

static void settle(void)
{
	if (gone) {
		gone = false;
		adb_reset();
	}
}

static void flush(void)
{
	while (conn >= 0 && out_off < out_len) {
		ssize_t n = send(conn, out + out_off, out_len - out_off, 0);
		if (n > 0) {
			out_off += (uint32_t)n;
			tx_bytes += (uint32_t)n;
		} else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
			return;
		} else {
			drop();
		}
	}
	if (out_off == out_len)
		out_off = out_len = 0;
}

static bool tcp_send(const void *buf, uint32_t len)
{
	if (conn < 0 || out_len || len > sizeof out)
		return false;
	memcpy(out, buf, len);
	out_len = len;
	flush();
	return true;
}

static void tcp_pump(void)
{
	sim_poll();
	flush();
	adb_poll();
}

static const struct adb_transport transport = { .send = tcp_send, .pump = tcp_pump };

void usb_init(const char *serialno)
{
	sim_console_start();
	static char banner[96];
	snprintf(banner, sizeof banner,
		 "ro.product.name=%s;ro.product.model=asteroid-embedded;ro.product.device=%s",
		 board->name, board->name);
	adb_init(&transport, banner);
	if (sim.adb_port <= 0)
		return;
	listener = socket(AF_INET, SOCK_STREAM, 0);
	fcntl(listener, F_SETFD, FD_CLOEXEC);
	int on = 1;
	setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
	struct sockaddr_in a = { .sin_family = AF_INET,
				 .sin_port = htons((uint16_t)sim.adb_port),
				 .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	if (bind(listener, (struct sockaddr *)&a, sizeof a) || listen(listener, 1)) {
		log_printf("adb: port %d taken, no adb\n", sim.adb_port);
		close(listener);
		listener = -1;
		return;
	}
	fcntl(listener, F_SETFL, O_NONBLOCK);
	log_printf("adb: adb connect 127.0.0.1:%d\n", sim.adb_port);
}

unsigned adb_tcp_fds(struct pollfd *fds, unsigned max)
{
	unsigned n = 0;
	if (listener >= 0 && !gone && n < max)
		fds[n++] = (struct pollfd){ .fd = listener, .events = POLLIN };
	if (conn >= 0 && n < max)
		fds[n++] = (struct pollfd){ .fd = conn,
					    .events = (short)(POLLIN | (out_len ? POLLOUT : 0)) };
	return n;
}

static void accept_host(void)
{
	int c = accept(listener, NULL, NULL);
	if (c < 0)
		return;
	/* adb probes a port it is already connected to; the live session
	 * stays. */
	if (conn >= 0) {
		close(c);
		return;
	}
	conn = c;
	fcntl(conn, F_SETFL, O_NONBLOCK);
	fcntl(conn, F_SETFD, FD_CLOEXEC);
	int on = 1;
	setsockopt(conn, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
	log_printf("adb: host connected\n");
}

static void receive(void)
{
	uint8_t buf[ADB_RX_MAX];
	for (;;) {
		uint32_t want = adb_get_rx_expected();
		if (!want || want > sizeof buf)
			want = sizeof buf;
		ssize_t n = recv(conn, buf, want, 0);
		if (n > 0) {
			rx_bytes += (uint32_t)n;
			adb_rx(buf, (uint32_t)n);
			if (conn < 0)
				return;
		} else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
			return;
		} else {
			drop();
			return;
		}
	}
}

void adb_tcp_ready(const struct pollfd *fds, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		if (!fds[i].revents)
			continue;
		if (fds[i].fd == listener)
			accept_host();
		else if (fds[i].fd == conn) {
			if (fds[i].revents & POLLOUT)
				flush();
			if (fds[i].revents & (POLLIN | POLLHUP | POLLERR))
				receive();
		}
	}
	if (conn >= 0 || gone)
		sim_wake();
}

void adb_tcp_close(void)
{
	if (conn >= 0)
		close(conn);
	if (listener >= 0)
		close(listener);
	conn = listener = -1;
}

void usb_pass(void)
{
}

void usb_poll(void)
{
	settle();
	tcp_pump();
	settle();
}

void usb_cable(bool present)
{
}

void usb_retry_soon(void)
{
}

uint32_t usb_get_next_ms(void)
{
	return conn >= 0 && (out_len || adb_has_pending()) ? 1 : UINT32_MAX;
}

bool usb_is_connected(void)
{
	return conn >= 0;
}

bool usb_has_host(void)
{
	return conn >= 0;
}

bool usb_is_resting(void)
{
	return conn < 0;
}

void usb_stall_poll(void)
{
}

bool usb_is_busy(void)
{
	return conn >= 0 && (out_len || adb_has_pending());
}

void usb_stats(uint32_t *received, uint32_t *sent)
{
	*received = rx_bytes;
	*sent = tx_bytes;
}
