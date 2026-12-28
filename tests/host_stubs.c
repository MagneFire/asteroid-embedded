/* Weak no-op defaults for hardware stubs that standalone host tests
 * otherwise redefine. Any test that wants to observe or fake one of
 * these provides its own strong definition. */
#include <stdint.h>
#include "device_state.h"

__attribute__((weak)) struct device_state device_get_state(void)
{
	return (struct device_state){ .awake = true, .screen = DEVICE_SCREEN_ON };
}

__attribute__((weak)) void log_printf(const char *fmt, ...)
{
}

__attribute__((weak)) uint32_t time_ms(void)
{
	return 0;
}

__attribute__((weak)) uint32_t time_us(void)
{
	return 0;
}

__attribute__((weak)) void delay_ms(uint32_t ms)
{
}

__attribute__((weak)) void wdt_feed(void)
{
}

__attribute__((weak)) void rotation_buffer(uint32_t *buf, uint32_t stride)
{
}

__attribute__((weak)) int i2c_init(unsigned bus, unsigned sda, unsigned scl, unsigned func,
				   uint32_t bus_hz)
{
	return 0;
}

__attribute__((weak)) void gpio_config(unsigned n, unsigned func, unsigned dir, unsigned pull,
				       unsigned drive_ma)
{
}

__attribute__((weak)) void gpio_irq_ack(unsigned gpio)
{
}

__attribute__((weak)) uint32_t irq_save(void)
{
	return 0;
}

__attribute__((weak)) void irq_restore(uint32_t cpsr)
{
}
