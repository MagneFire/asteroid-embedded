/* The Apollo3 seen from the application processor over SWD: memory
 * reads and writes are all the link gives, and everything else (halting
 * the core, its registers, calling the boot ROM's flash helpers) is done
 * through the core's debug registers with them. */
#ifndef SWD_H
#define SWD_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* read_block and write_block move len bytes of whole words at once, 0 on
 * success; either may be NULL, and a failed one is done again word by
 * word. now_us is a free-running clock, or NULL to count the time in
 * sleep_us alone. */
struct swd_link {
	int (*read)(void *ctx, uint32_t addr, uint32_t *val);
	int (*write)(void *ctx, uint32_t addr, uint32_t val);
	void (*sleep_us)(void *ctx, uint32_t us);
	void *ctx;
	int (*read_block)(void *ctx, uint32_t addr, void *buf, uint32_t len);
	int (*write_block)(void *ctx, uint32_t addr, const void *buf, uint32_t len);
	/* Ends the session on the link's side, or NULL. */
	void (*end)(void *ctx);
	uint32_t (*now_us)(void *ctx);
};

#define SWD_FLASH_SIZE 0x100000u
#define SWD_FLASH_PAGE 0x2000u
/* Nothing below this is ever erased or written: the boot loader. */
#define SWD_FLASH_FIRST 0x0000c000u
/* Our settings and then the stock data pages: only a restore writes them. */
#define SWD_IMAGE_END  0x000e8000u
#define SWD_SRAM_BASE  0x10000000u
#define SWD_SRAM_END   0x10060000u
#define SWD_INFO0_BASE 0x50020000u
#define SWD_INFO0_SIZE 0x2000u
#define SWD_BOX_BASE   0x1005f800u
#define SWD_ROM_BASE   0x08000000u
#define SWD_ROM_END    0x08010000u
#define SWD_DHCSR      0xe000edf0u
#define SWD_WDT_CFG    0x40024000u

enum swd_error {
	SWD_OK = 0,
	SWD_ERR_LINK = -1,
	SWD_ERR_REFUSED = -2,
	SWD_ERR_WATCHDOG = -3,
	SWD_ERR_IN_ROM = -4,
	SWD_ERR_TAKE = -5,
	SWD_ERR_PARK = -6,
	SWD_ERR_ERASE = -7,
	SWD_ERR_PROGRAM = -8,
	SWD_ERR_VERIFY = -9,
	SWD_ERR_STOPPED = -10,
	SWD_ERR_LOAD = -11,
	SWD_ERR_START = -12
};

int swd_read(const struct swd_link *link, uint32_t addr, uint32_t *val);
int swd_write(const struct swd_link *link, uint32_t addr, uint32_t val);
int swd_read_block(const struct swd_link *link, uint32_t addr, uint32_t *buf, uint32_t words)
	__attribute__((warn_unused_result));

int swd_halt(const struct swd_link *link);
int swd_run(const struct swd_link *link);
int swd_unmask(const struct swd_link *link);
bool swd_is_halted(const struct swd_link *link);
/* Turns debug on without halting the core. */
int swd_debug_enable(const struct swd_link *link) __attribute__((warn_unused_result));
int swd_reg_read(const struct swd_link *link, unsigned reg, uint32_t *val)
	__attribute__((warn_unused_result));

/* Halts the core for loading or flashing, with the watchdog and the interrupts off. */
int swd_take(const struct swd_link *link) __attribute__((warn_unused_result));
/* Leaves the core in a loop in SRAM with the interrupts off, for when it
 * must not run from flash and the debug session ends. */
int swd_park(const struct swd_link *link);
/* A system reset requested from a halt, after which the chip runs from
 * its boot loader. */
int swd_reset(const struct swd_link *link);
/* A system reset that halts before the image runs. The boot loader's
 * halt request is cleared again, so later resets run the image. */
int swd_reset_halt(const struct swd_link *link);

/* Why an image is refused, or NULL: its vector table must point into
 * SRAM for the stack and into itself for the entry. */
const char *swd_image_check(const uint8_t *img, uint32_t size, uint32_t base);
/* Why loading size bytes at base in SRAM is refused, or NULL. */
const char *swd_ram_check(uint32_t base, uint32_t size);
/* Why a flash write of size bytes at addr is refused, or NULL. */
const char *swd_flash_check(uint32_t addr, uint32_t size);

/* Loads an image linked at an SRAM address and starts it there. */
int swd_ram_run(const struct swd_link *link, const uint8_t *img, uint32_t size, uint32_t base)
	__attribute__((warn_unused_result));
/* Erases, programs and reads back whole pages; progress returning false stops it. */
int swd_flash(const struct swd_link *link, uint32_t addr, const uint8_t *img, uint32_t size,
	      bool (*progress)(uint32_t done, uint32_t total)) __attribute__((warn_unused_result));

enum swd_flash_phase {
	SWD_FLASH_UNTOUCHED,
	SWD_FLASH_WRITING,
	SWD_FLASH_DONE,
	SWD_FLASH_FAILED
};

/* The same a page per step, for a caller that has other work between
 * pages. begin takes the core and erases the first page; step returns 1
 * while pages are left and 0 once all are written; finish does the rest
 * at once; abort parks the core in SRAM unless the flash is done or
 * never got to an erase. */
struct swd_flash {
	const struct swd_link *link;
	const uint8_t *img;
	uint32_t addr, size, off;
	enum swd_flash_phase phase;
	enum swd_error error;
	bool rom_active;
};

int swd_flash_begin(struct swd_flash *flash, const struct swd_link *link, uint32_t addr,
		    const uint8_t *img, uint32_t size) __attribute__((warn_unused_result));
int swd_flash_step(struct swd_flash *flash) __attribute__((warn_unused_result));
int swd_flash_finish(struct swd_flash *flash) __attribute__((warn_unused_result));
int swd_flash_abort(struct swd_flash *flash);
uint32_t swd_flash_get_done(const struct swd_flash *flash);

/* Ends the debug session with the core running. */
int swd_end(const struct swd_link *link);
#endif
