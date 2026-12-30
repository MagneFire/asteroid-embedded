#include <errno.h>
#include <string.h>
#include "asteroid.h"
#include "soc/qcom/bgcom.h"

#define SPI_QUP      3
#define SPI_FUNCTION 1
#define SPI_HZ       9600000
#define PIN_SELECT   10
#define PIN_MA       6

#define REG_STATUS    0x05
#define REG_COUNT     5
#define FILL_INDEX    3
#define STATUS_AWAKE  BIT(31)
#define WAKE_TRIES    100
#define OP_WRITE_FIFO 0x40
#define OP_READ_FIFO  0x41
#define DUMMY_LENGTH  3

static const uint8_t spi_pins[3] = { 8, 9, 11 };
static bool opened;

int bgcom_open(void)
{
	gpio_set(PIN_SELECT, 1);
	gpio_config(PIN_SELECT, 0, GPIO_OUTPUT, GPIO_PULL_UP, PIN_MA);
	int ret = spi_init(SPI_QUP, spi_pins, SPI_FUNCTION, 0, SPI_HZ);
	opened = true;
	if (ret)
		bgcom_close();
	return ret;
}

void bgcom_close(void)
{
	if (!opened)
		return;
	opened = false;
	spi_release(SPI_QUP);
	for (unsigned i = 0; i < ARRAY_SIZE(spi_pins); i++)
		gpio_config(spi_pins[i], 0, GPIO_INPUT, GPIO_PULL_NONE, PIN_MA);
	gpio_config(PIN_SELECT, 0, GPIO_INPUT, GPIO_PULL_UP, PIN_MA);
}

static int transfer(const uint8_t *header, unsigned header_len, const uint32_t *tx_words,
		    uint32_t *rx_words, uint32_t count)
{
	if (!opened)
		return -ENODEV;
	gpio_set(PIN_SELECT, 0);
	int ret = spi_xfer(SPI_QUP, header, NULL, header_len);
	if (!ret)
		ret = spi_xfer(SPI_QUP, (const uint8_t *)tx_words, (uint8_t *)rx_words, count * 4);
	gpio_set(PIN_SELECT, 1);
	return ret;
}

/* The words are sent as zeros while the answer replaces them: spi_xfer
 * has sent a chunk before it stores what came back. */
static int read_words(const uint8_t *header, unsigned header_len, uint32_t *words, uint32_t count)
{
	memset(words, 0, count * 4);
	return transfer(header, header_len, words, words, count);
}

int bgcom_read_state(struct bgcom_state *state)
{
	static const uint8_t header[1 + DUMMY_LENGTH] = { REG_STATUS };
	uint32_t regs[REG_COUNT];
	for (unsigned i = 0; i < WAKE_TRIES; i++) {
		int ret = read_words(header, sizeof header, regs, REG_COUNT);
		if (ret)
			return ret;
		/* A bus that nothing drives reads as all ones or zeros. */
		if (regs[0] & STATUS_AWAKE && regs[0] != UINT32_MAX) {
			state->status = regs[0];
			state->to_read = regs[FILL_INDEX] & 0xffff;
			state->to_write = regs[FILL_INDEX] >> 16;
			return 0;
		}
		delay_ms_fed(1);
	}
	log_printf("bgcom: BG not awake, status %08lx\n", (unsigned long)regs[0]);
	return -ETIMEDOUT;
}

int bgcom_read_fifo(uint32_t *words, uint32_t count)
{
	static const uint8_t header[1 + DUMMY_LENGTH] = { OP_READ_FIFO };
	return read_words(header, sizeof header, words, count);
}

int bgcom_write_fifo(const uint32_t *words, uint32_t count)
{
	static const uint8_t header[1] = { OP_WRITE_FIFO };
	return transfer(header, sizeof header, words, NULL, count);
}
