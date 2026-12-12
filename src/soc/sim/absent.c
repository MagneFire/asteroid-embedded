#include "asteroid.h"
#include "bt/bt.h"
#include "gpu/a3xx.h"
#include "gpu/draw.h"
#include "screenshot/screenshot.h"
#include "sim.h"

const struct battery_driver battery_max17050;
const struct gauge_driver gauge_max17050;

bool gauge_model_load(void)
{
	return false;
}

void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull, unsigned drive_ma)
{
}

unsigned gpio_get(unsigned n)
{
	return 0;
}

void gpio_set(unsigned n, unsigned v)
{
}

uint32_t gpio_raw_config(unsigned n)
{
	return 0;
}

void gpio_irq_init(void)
{
}

int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	return -1;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	return -1;
}

uint8_t pmic_read(uint32_t addr)
{
	return 0;
}

void pmic_write(uint32_t addr, uint8_t val)
{
}

int regulator_on(uint32_t id, uint32_t uv)
{
	return -1;
}

int regulator_off(uint32_t id)
{
	return -1;
}

void uart_stats(unsigned uart, uint32_t *rx, uint32_t *tx, uint32_t *errors)
{
	*rx = *tx = *errors = 0;
}

bool gpu_init(void)
{
	return false;
}

bool gpu_selftest(void)
{
	return false;
}

void *gpu_alloc(uint32_t size, uint32_t align)
{
	return NULL;
}

void gpu_draw_layer_at(uint32_t tex_addr, uint32_t width, uint32_t height, uint32_t pitch_bytes,
		       int x, int y, float alpha)
{
}

void gpu_draw_layer_round(uint32_t tex_addr, uint32_t width, uint32_t height, uint32_t pitch_bytes,
			  int x, int y, float alpha)
{
}

void gpu_draw_layer_parts(uint32_t tex_addr, uint32_t width, uint32_t height, uint32_t pitch_bytes,
			  int x, int y, float alpha, const struct gpu_rect *parts, unsigned n)
{
}

bool bt_present(void)
{
	return false;
}

int bt_start(const uint8_t *bdaddr, struct bt_info *info)
{
	return -1;
}

void bt_stop(void)
{
}

bool bt_running(void)
{
	return false;
}

bool bt_host_wake(void)
{
	return false;
}

void bt_lpm_poll(void)
{
}

uint32_t bt_lpm_next_ms(void)
{
	return UINT32_MAX;
}

bool bt_can_sleep(void)
{
	return true;
}

void bt_sleep(bool asleep)
{
}

void hci_set_handler(hci_packet_fn fn)
{
}

void hci_poll(void)
{
}

int hci_send(uint8_t type, const uint8_t *p, unsigned n)
{
	return -1;
}

void hci_link_wakes(uint32_t *irqs, uint32_t *empty)
{
	*irqs = *empty = 0;
}

void usb_init(const char *serialno)
{
	sim_console_start();
}

void usb_pass(void)
{
}

void usb_poll(void)
{
}

void usb_cable(bool present, bool edge)
{
}

uint32_t usb_next_ms(void)
{
	return UINT32_MAX;
}

bool usb_connected(void)
{
	return false;
}

bool usb_resting(void)
{
	return true;
}

bool usb_busy(void)
{
	return false;
}

void usb_stats(uint32_t *rx, uint32_t *tx)
{
	*rx = *tx = 0;
}
