/* What the application processors have and this chip has not: no USB,
 * no eMMC to read vendor files from, no GPU and no screenshots, no
 * MAX17050 gauge, and no UART in use. The console goes over SWD instead
 * (swdbox.c), and the USB calls of the main loop serve the link to the
 * application processor. */
#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "bt/bt.h"
#include "storage/firmware.h"
#include "storage/storage.h"
#include "console/console.h"
#include "screenshot/screenshot.h"
#include "usb/adb.h"
#include "usb/usb.h"
#include "gpu/gpu.h"
#include "companion/companion.h"
#include "soc/gauge_max17050.h"

void usb_init(const char *serialno)
{
	companion_init();
}

void usb_cable(bool present)
{
}

void usb_retry_soon(void)
{
}

/* Keys typed into the console over SWD wait for the next pass. */
uint32_t usb_get_next_ms(void)
{
	return swd_is_wanted() && (device_get_state().awake || swdbox_is_busy()) ?
		       1 :
		       companion_get_next_ms();
}

bool dcd_is_stuck(void)
{
	return false;
}

void usb_pass(void)
{
	companion_pass();
}

void usb_poll(void)
{
	swdbox_poll();
	companion_poll();
}

bool usb_is_connected(void)
{
	return false;
}

bool usb_has_host(void)
{
	return false;
}

bool usb_is_resting(void)
{
	return companion_is_resting();
}

void usb_stall_poll(void)
{
}

bool usb_is_busy(void)
{
	return companion_get_next_ms() == 0;
}

bool store_is_quiet(void)
{
	return companion_get_store_wait_ms() == 0;
}

uint32_t store_get_quiet_wait_ms(void)
{
	return companion_get_store_wait_ms();
}

void usb_stats(uint32_t *received, uint32_t *sent)
{
	*received = *sent = 0;
}

void screenshot_poll(void)
{
}

void emmc_idle(void)
{
}

int soc_dload_mode(bool on)
{
	return -ENODEV;
}

int soc_ram_boot(const uint8_t *kernel)
{
	return -ENODEV;
}

bool gpu_init(void)
{
	return false;
}

bool gpu_selftest(void)
{
	return false;
}

const struct battery_driver battery_max17050;
const struct gauge_driver gauge_max17050;

bool gauge_model_load(void)
{
	return false;
}

const void *firmware_get(const char *name, uint32_t *size)
{
	return NULL;
}

int firmware_read(const char *path, uint32_t off, void *buf, uint32_t len)
{
	return -ENODEV;
}

int uart_init(unsigned uart, unsigned first_gpio, unsigned func, uint32_t baud, bool flow)
{
	return -ENODEV;
}

int uart_set_baud(unsigned uart, uint32_t baud)
{
	return -ENODEV;
}

int uart_write(unsigned uart, const uint8_t *p, unsigned n)
{
	return -ENODEV;
}

unsigned uart_read(unsigned uart, uint8_t *p, unsigned n)
{
	return 0;
}

bool uart_is_cts_active(unsigned uart)
{
	return false;
}

void uart_stop(unsigned uart)
{
}

bool uart_is_idle(unsigned uart)
{
	return true;
}

void uart_hold_rx(unsigned uart, bool hold)
{
}

void uart_get_stats(unsigned uart, struct uart_stats *stats)
{
	memset(stats, 0, sizeof *stats);
}

int bt_file_init(void)
{
	return 0;
}

void bt_file_set_subscribed(uint16_t attr, bool enabled)
{
}

void bt_file_disconnected(void)
{
}

void bt_file_poll(void)
{
}

bool bt_file_is_active(void)
{
	return false;
}

const char *adb_fs_rm(const char *name)
{
	return "no adb files on this chip";
}

void screenshot_to_file(int layer)
{
	log_printf("shot: no frame buffer to take it from\n");
}

bool screenshot_is_busy(void)
{
	return false;
}
