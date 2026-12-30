/* The AP's side of the BG's SPI slave, down to the bytes on the bus. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "soc/qcom/bgcom.c"
#include "check.h"

static uint32_t now, status, fill, fifo[8];
static uint8_t sent[64];
static unsigned sent_len, transfers, select_level = 1, releases, asleep_reads;
static int init_result, transfer_result;

void delay_ms_fed(uint32_t duration_ms)
{
	now += duration_ms;
}

void gpio_set(unsigned gpio, unsigned value)
{
	CHECK(gpio == 10);
	if (!value) {
		sent_len = 0;
		transfers++;
	}
	select_level = value;
}

int spi_init(unsigned qup, const uint8_t pins[3], unsigned func, unsigned mode, uint32_t rate_hz)
{
	CHECK(qup == 3 && pins[0] == 8 && pins[1] == 9 && pins[2] == 11 && func == 1 && !mode &&
	      rate_hz == 9600000);
	return init_result;
}

void spi_release(unsigned qup)
{
	CHECK(qup == 3 && select_level);
	releases++;
}

static void answer(uint8_t *out, unsigned len)
{
	uint32_t regs[5] = { status, 0, 0, fill, 0 };
	if (sent[0] == 0x05) {
		if (asleep_reads) {
			asleep_reads--;
			regs[0] &= ~BIT(31);
		}
		CHECK(sent_len == 4 && len == sizeof regs);
		memcpy(out, regs, len);
	} else {
		CHECK(sent[0] == 0x41 && sent_len == 4 && len <= sizeof fifo);
		memcpy(out, fifo, len);
	}
}

int spi_xfer(unsigned qup, const uint8_t *tx_buf, uint8_t *rx_buf, unsigned len)
{
	CHECK(qup == 3 && !select_level);
	if (transfer_result)
		return transfer_result;
	if (rx_buf) {
		answer(rx_buf, len);
	} else {
		memcpy(sent + sent_len, tx_buf, len);
		sent_len += len;
	}
	return 0;
}

static void test_open(void)
{
	struct bgcom_state state;
	uint32_t word = 0;
	CHECK(bgcom_read_state(&state) == -ENODEV && bgcom_write_fifo(&word, 1) == -ENODEV);
	bgcom_close();
	CHECK(!releases);
	init_result = -EIO;
	CHECK(bgcom_open() == -EIO && releases == 1);
	init_result = 0;
	CHECK(!bgcom_open());
}

static void test_state(void)
{
	struct bgcom_state state;
	status = 0xf8000000;
	fill = 0x00f00003;
	CHECK(!bgcom_read_state(&state) && state.to_read == 3 && state.to_write == 0xf0 &&
	      state.status == status);
	CHECK(!memcmp(sent, (uint8_t[]){ 5, 0, 0, 0 }, 4) && select_level);
	asleep_reads = 3;
	transfers = 0;
	CHECK(!bgcom_read_state(&state) && transfers == 4);
	/* A bus that nothing drives. */
	status = UINT32_MAX;
	uint32_t start_t = now;
	CHECK(bgcom_read_state(&state) == -ETIMEDOUT && now - start_t <= 200);
	status = 0;
	CHECK(bgcom_read_state(&state) == -ETIMEDOUT);
	status = 0xf8000000;
	transfer_result = -ETIMEDOUT;
	CHECK(bgcom_read_state(&state) == -ETIMEDOUT && select_level);
	transfer_result = 0;
}

static void test_fifo(void)
{
	const uint32_t out[2] = { 0x04030201, 0x08070605 };
	uint32_t received[2];
	CHECK(!bgcom_write_fifo(out, 2) && sent_len == 9);
	CHECK(!memcmp(sent, (uint8_t[]){ 0x40, 1, 2, 3, 4, 5, 6, 7, 8 }, 9));
	fifo[0] = 0x11223344;
	fifo[1] = 0x55667788;
	CHECK(!bgcom_read_fifo(received, 2) && received[0] == fifo[0] && received[1] == fifo[1]);
	bgcom_close();
	CHECK(releases == 2 && bgcom_read_fifo(received, 1) == -ENODEV);
}

int main(void)
{
	test_open();
	test_state();
	test_fifo();
	printf("bgcom_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
