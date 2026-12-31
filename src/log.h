/* The log in persistent RAM, which survives a warm reset. */
#ifndef LOG_H
#define LOG_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct ramoops_layout;

void log_init(void);
void log_record(const char *text);
/* log_record was called since the boot. */
bool log_has_record(void);
void log_export(volatile uint8_t *region, const struct ramoops_layout *layout);
const char *log_get_previous_record(void);

#define BOOT_STAGE(s) \
	((uint32_t)(s)[0] | (uint32_t)(s)[1] << 8 | (uint32_t)(s)[2] << 16 | (uint32_t)(s)[3] << 24)

void boot_stage(uint32_t tag);
const char *boot_get_reason(void);
const char *boot_get_previous_stage(void);
bool boot_has_previous_run(void);
bool log_is_ring_lost(void);
uint32_t log_get_previous_end(void);
void log_set_sink(void (*output)(const char *text, size_t len));
void log_grep(const char *pat, unsigned lines, void (*out)(const char *text, size_t len, void *ctx),
	      void *ctx);
uint32_t log_get_end(void);
uint32_t log_lines_from(unsigned lines);
size_t log_read(uint32_t *pos, uint32_t end, char *buf, size_t max);
#endif
