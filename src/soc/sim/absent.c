#include <string.h>
#include "asteroid.h"
#include "board/board.h"
#include "bt/bt.h"
#include "gpu/gpu.h"
#include "gpu/draw.h"
#include "screenshot/screenshot.h"
#include "sim.h"
#include "soc/gauge_max17050.h"
#include "soc/stacks.h"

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

uint32_t gpio_read_raw_config(unsigned gpio)
{
	return 0;
}

void gpio_irq_init(void)
{
}

int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func, uint32_t bus_hz)
{
	return -ENODEV;
}

int i2c_xfer(unsigned bus, uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
	return -ENODEV;
}

uint8_t pmic_read(uint32_t addr)
{
	return 0;
}

void pmic_write(uint32_t addr, uint8_t val)
{
}

int regulator_enable(uint32_t regulator, uint32_t voltage_uv)
{
	return -ENODEV;
}

int regulator_disable(uint32_t regulator)
{
	return -ENODEV;
}

void uart_get_stats(unsigned uart, struct uart_stats *stats)
{
	memset(stats, 0, sizeof *stats);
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

bool bt_is_present(void)
{
	return false;
}

int bt_start(const uint8_t *bdaddr, struct bt_info *info)
{
	return -ENODEV;
}

void bt_stop(void)
{
}

bool bt_is_running(void)
{
	return false;
}

void bt_lpm_poll(void)
{
}

uint32_t bt_lpm_get_next_ms(void)
{
	return UINT32_MAX;
}

bool bt_can_power_collapse(void)
{
	return true;
}

void bt_power_collapse(bool down)
{
}

void hci_set_handler(hci_packet_fn fn)
{
}

void hci_poll(void)
{
}

bool hci_poll_batch(unsigned max_packets)
{
	return false;
}

int hci_send(uint8_t type, const uint8_t *p, unsigned n)
{
	return -ENODEV;
}

bool hci_link_is_attached(void)
{
	return false;
}

void hci_link_wakes(uint32_t *irqs, uint32_t *empty)
{
	*irqs = *empty = 0;
}

/* The simulator runs on the host's own stacks. */
const struct stack_area stack_areas[1];
const unsigned stack_area_count = 0;

uint32_t stack_area_get_peak(const struct stack_area *area)
{
	return 0;
}
