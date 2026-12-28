/* The Apollo3 over SWD, through memory reads and writes alone. The core
 * is halted, run and read through its debug registers (DHCSR, DCRSR,
 * DCRDR). Flash is written the way the chip's own firmware does it, by
 * the boot ROM's page erase and program helpers: the halted core is
 * pointed at the helper with its arguments in r0-r3 and a return address
 * on a breakpoint in SRAM, and halts there when the helper returns. Only
 * pages from SWD_FLASH_FIRST up are ever touched, and only the two main
 * array helpers are called; the info space and the protection settings,
 * which can lock the debugger out for good, have helpers of their own
 * that this never calls. */
#include <string.h>
#include "swd.h"

#define DHCSR           SWD_DHCSR
#define DCRSR           0xe000edf4u
#define DCRDR           0xe000edf8u
#define DEMCR           0xe000edfcu
#define AIRCR           0xe000ed0cu
#define VTOR            0xe000ed08u
#define MPU_CTRL        0xe000ed94u
#define ICSR            0xe000ed04u
#define ICSR_PENDCLR    ((1u << 27) | (1u << 25)) /* PendSV, SysTick */
#define SYST_CSR        0xe000e010u
#define FPCCR           0xe000ef34u
#define FPCCR_LSPACT    (1u << 0)
#define AIRCR_CLRACTIVE 0x05fa0002u
#define DBGKEY          0xa05f0000u
#define C_DEBUGEN       (1u << 0)
#define C_HALT          (1u << 1)
#define C_MASKINTS      (1u << 3)
#define S_REGRDY        (1u << 16)
#define S_HALT          (1u << 17)
#define REGWNR          (1u << 16)
#define AIRCR_RESET     0x05fa0004u
#define VC_CORERESET    (1u << 0)
#define VC_FAULTS       0x7f0u /* MMERR, NOCPERR, CHKERR, STATERR, BUSERR, INTERR, HARDERR */
#define BOOTLDR         0x400401a0u
#define BOOTLDR_SECURE  (3u << 26)
#define SECURE_ENABLED  (1u << 26)
#define SCRATCH0        0x400401b0u
#define SCRATCH0_HALT   1u
#define RESET_SETTLE_US 100000u
#define WDT_CFG         SWD_WDT_CFG
#define WDT_ENABLED     1u
#define NVIC_ICER0      0xe000e180u
#define NVIC_ICPR0      0xe000e280u

#define REG_SP      13
#define REG_LR      14
#define REG_PC      15
#define REG_XPSR    16
#define REG_MSP     17
#define REG_SPECIAL 20 /* CONTROL, FAULTMASK, BASEPRI, PRIMASK */
#define XPSR_THUMB  0x01000000u

#define ROM_PAGE_ERASE   0x08000051u
#define ROM_PROGRAM_MAIN 0x08000055u
#define PROGRAM_KEY      0x12344321u
#define FLASH_INSTANCE   0x80000u

/* SRAM the helpers' calls use: the breakpoint they return to, the page
 * being written and a stack; and a loop with a vector table of its own
 * for a core left parked. */
#define BKPT_ADDR       SWD_SRAM_BASE
#define BKPT_WORD       0xbe00be00u
#define PARK_ADDR       (SWD_SRAM_BASE + 0x40u)
#define PARK_WORD       0xe7fee7feu
#define PARK_TABLE      (SWD_SRAM_BASE + 0x100u)
#define PARK_VECTORS    48u
#define PAGE_BUF        (SWD_SRAM_BASE + 0x1000u)
#define CALL_STACK      (SWD_SRAM_BASE + 0x8000u)
#define CALL_TIMEOUT_US 2000000u
#define ROM_TRIES       5

int swd_read(const struct swd_link *l, uint32_t addr, uint32_t *val)
{
	return l->read(l->ctx, addr, val);
}

int swd_write(const struct swd_link *l, uint32_t addr, uint32_t val)
{
	return l->write(l->ctx, addr, val);
}

int swd_read_block(const struct swd_link *l, uint32_t addr, uint32_t *buf, uint32_t words)
{
	if (l->read_block && !l->read_block(l->ctx, addr, buf, 4 * words))
		return 0;
	for (uint32_t i = 0; i < words; i++)
		if (swd_read(l, addr + 4 * i, &buf[i]))
			return SWD_ERR_LINK;
	return 0;
}

static int swd_write_block(const struct swd_link *link, uint32_t addr, const uint32_t *buf,
			   uint32_t words)
{
	if (link->write_block && !link->write_block(link->ctx, addr, buf, 4 * words))
		return 0;
	for (uint32_t i = 0; i < words; i++)
		if (swd_write(link, addr + 4 * i, buf[i]))
			return SWD_ERR_LINK;
	return 0;
}

bool swd_is_halted(const struct swd_link *link)
{
	uint32_t v;
	return !swd_read(link, DHCSR, &v) && (v & S_HALT);
}

/* A failed read ends the wait at once: each one may already have
 * retried for as long as the link allows. */
static int wait_dhcsr(const struct swd_link *l, uint32_t bit, uint32_t us, uint32_t step)
{
	uint32_t t0 = l->now_us ? l->now_us(l->ctx) : 0, slept = 0;
	for (;;) {
		uint32_t v;
		if (swd_read(l, DHCSR, &v))
			return SWD_ERR_LINK;
		if (v & bit)
			return 0;
		if ((l->now_us ? l->now_us(l->ctx) - t0 : slept) >= us)
			return SWD_ERR_LINK;
		l->sleep_us(l->ctx, step);
		slept += step;
	}
}

static int wait_halt(const struct swd_link *l, uint32_t us)
{
	return wait_dhcsr(l, S_HALT, us, 100);
}

int swd_halt(const struct swd_link *l)
{
	if (swd_write(l, DHCSR, DBGKEY | C_DEBUGEN | C_HALT))
		return SWD_ERR_LINK;
	return wait_halt(l, 100000);
}

/* C_MASKINTS may only change while the core is halted: set it with the
 * halt still asserted, then release the halt with it unchanged. */
static int release(const struct swd_link *l, bool mask)
{
	uint32_t m = mask ? C_MASKINTS : 0;
	if (swd_write(l, DHCSR, DBGKEY | C_DEBUGEN | C_HALT | m))
		return SWD_ERR_LINK;
	return swd_write(l, DHCSR, DBGKEY | C_DEBUGEN | m);
}

int swd_run(const struct swd_link *l)
{
	return release(l, false);
}

int swd_debug_enable(const struct swd_link *link)
{
	uint32_t v;
	if (swd_read(link, DHCSR, &v))
		return SWD_ERR_LINK;
	if (!(v & C_DEBUGEN) &&
	    (swd_write(link, DHCSR, DBGKEY | C_DEBUGEN) || swd_read(link, DHCSR, &v)))
		return SWD_ERR_LINK;
	return v & C_DEBUGEN ? 0 : SWD_ERR_LINK;
}

/* The driver's own recovery after a reset can leave the mask on; the
 * core then sleeps through every interrupt until the watchdog, and the
 * mask outlives that reset too. */
int swd_unmask(const struct swd_link *l)
{
	uint32_t v;
	if (swd_read(l, DHCSR, &v))
		return SWD_ERR_LINK;
	if (!(v & C_MASKINTS) || (v & S_HALT))
		return 0;
	if (swd_write(l, DHCSR, DBGKEY | C_DEBUGEN | C_HALT | C_MASKINTS) || wait_halt(l, 100000))
		return SWD_ERR_LINK;
	return release(l, false);
}

static int reg_ready(const struct swd_link *l)
{
	return wait_dhcsr(l, S_REGRDY, 1000, 10);
}

int swd_reg_read(const struct swd_link *l, unsigned reg, uint32_t *val)
{
	if (swd_write(l, DCRSR, reg) || reg_ready(l))
		return SWD_ERR_LINK;
	return swd_read(l, DCRDR, val);
}

static int swd_reg_write(const struct swd_link *link, unsigned reg, uint32_t val)
{
	if (swd_write(link, DCRDR, val) || swd_write(link, DCRSR, reg | REGWNR))
		return SWD_ERR_LINK;
	return reg_ready(link);
}

static int vector_catch(const struct swd_link *l, uint32_t set, uint32_t clear)
{
	uint32_t demcr;
	if (swd_read(l, DEMCR, &demcr))
		return SWD_ERR_LINK;
	return swd_write(l, DEMCR, (demcr & ~clear) | set);
}

/* Halted inside a boot ROM helper, the vendor's firmware may be in the
 * middle of a flash write of its own: let it finish first. */
static int halt_outside_rom(const struct swd_link *l)
{
	for (unsigned i = 0; i < ROM_TRIES; i++) {
		uint32_t pc;
		if (swd_halt(l) || swd_reg_read(l, REG_PC, &pc))
			return SWD_ERR_LINK;
		if (pc < SWD_ROM_BASE || pc >= SWD_ROM_END)
			return SWD_OK;
		if (release(l, false))
			return SWD_ERR_LINK;
		l->sleep_us(l->ctx, 2000);
	}
	return SWD_ERR_IN_ROM;
}

int swd_take(const struct swd_link *l)
{
	int ret = halt_outside_rom(l);
	if (ret)
		return ret;
	/* The watchdog runs on in a halt and would reset the chip midway.
	 * A locked one takes no write, so it is read back. */
	uint32_t wdt;
	if (swd_write(l, WDT_CFG, 0) || swd_read(l, WDT_CFG, &wdt))
		return SWD_ERR_LINK;
	if (wdt & WDT_ENABLED)
		return SWD_ERR_WATCHDOG;
	if (swd_write(l, NVIC_ICER0, ~0u) || swd_write(l, NVIC_ICPR0, ~0u))
		return SWD_ERR_LINK;
	/* Faults are not masked, and the vendor's handlers would take them:
	 * they halt the core instead. The vendor's MPU could keep the
	 * breakpoint in SRAM from running. */
	if (vector_catch(l, VC_FAULTS, 0) || swd_write(l, MPU_CTRL, 0) ||
	    swd_reg_write(l, REG_SPECIAL, 1))
		return SWD_ERR_LINK;
	return SWD_OK;
}

/* The reset is requested with the core still halted, so it never runs
 * on from where the tool left it; debug stays enabled until the chip is
 * back from the boot loader. */
int swd_reset(const struct swd_link *l)
{
	/* C_MASKINTS outlives the reset: left on from the ROM calls, the
	 * image would sleep with every interrupt masked until the watchdog. */
	if (swd_write(l, DHCSR, DBGKEY | C_DEBUGEN | C_HALT) ||
	    vector_catch(l, 0, VC_CORERESET | VC_FAULTS))
		return SWD_ERR_LINK;
	return swd_write(l, AIRCR, AIRCR_RESET) ? SWD_ERR_LINK : 0;
}

/* As the vendor's driver does it: with the secure boot loader in use
 * it is asked through SCRATCH0 to halt before the image; otherwise the
 * reset is caught as it happens. */
int swd_reset_halt(const struct swd_link *l)
{
	uint32_t boot, v;
	if (swd_write(l, DHCSR, DBGKEY | C_DEBUGEN | C_HALT) || swd_read(l, BOOTLDR, &boot))
		return SWD_ERR_LINK;
	bool secure = (boot & BOOTLDR_SECURE) == SECURE_ENABLED;
	int ret;
	if (secure)
		ret = swd_read(l, SCRATCH0, &v) || swd_write(l, SCRATCH0, v | SCRATCH0_HALT);
	else
		ret = vector_catch(l, VC_CORERESET, 0);
	if (ret || swd_write(l, AIRCR, AIRCR_RESET))
		return SWD_ERR_LINK;
	l->sleep_us(l->ctx, RESET_SETTLE_US);
	/* The reset can take the debug port down with the chip: the first
	 * access only finds that out, and the link is set up again for the
	 * next one. */
	swd_read(l, DHCSR, &v);
	ret = wait_halt(l, 1000000);
	if (secure && (swd_read(l, SCRATCH0, &v) || swd_write(l, SCRATCH0, v & ~SCRATCH0_HALT)))
		ret = SWD_ERR_LINK;
	return vector_catch(l, 0, VC_CORERESET) || ret ? SWD_ERR_LINK : 0;
}

/* The loop and its table are written before the flash starts, so that
 * a core let go without the tool (the device closed, the tool killed)
 * faults into the loop from the breakpoint and not into flash. */
static int park_setup(const struct swd_link *l)
{
	if (swd_write(l, PARK_ADDR, PARK_WORD))
		return SWD_ERR_LINK;
	if (swd_write(l, PARK_TABLE, CALL_STACK))
		return SWD_ERR_LINK;
	for (uint32_t i = 1; i < PARK_VECTORS; i++)
		if (swd_write(l, PARK_TABLE + 4 * i, PARK_ADDR | 1))
			return SWD_ERR_LINK;
	return swd_write(l, VTOR, PARK_TABLE);
}

int swd_park(const struct swd_link *l)
{
	if ((!swd_is_halted(l) && swd_halt(l)) || park_setup(l))
		return SWD_ERR_LINK;
	if (swd_reg_write(l, REG_MSP, CALL_STACK) || swd_reg_write(l, REG_SP, CALL_STACK) ||
	    swd_reg_write(l, REG_XPSR, XPSR_THUMB) || swd_reg_write(l, REG_PC, PARK_ADDR) ||
	    swd_reg_write(l, REG_SPECIAL, 1))
		return SWD_ERR_LINK;
	return vector_catch(l, 0, VC_CORERESET | VC_FAULTS);
}

static uint32_t word_at(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

const char *swd_image_check(const uint8_t *img, uint32_t size, uint32_t base)
{
	if (size < 8)
		return "image too small for a vector table";
	uint32_t sp = word_at(img), pc = word_at(img + 4);
	if (sp <= SWD_SRAM_BASE || sp > SWD_SRAM_END || (sp & 7))
		return "initial stack pointer outside SRAM";
	if (!(pc & 1))
		return "reset vector is not Thumb code";
	if ((pc & ~1u) < base || (pc & ~1u) - base >= size)
		return "reset vector outside the image";
	return NULL;
}

const char *swd_ram_check(uint32_t base, uint32_t size)
{
	if (base < SWD_SRAM_BASE || base >= SWD_SRAM_END)
		return "load address outside SRAM";
	if (base & 0x7f)
		return "load address not 128-byte aligned";
	if (!size || size > SWD_SRAM_END - base)
		return "image does not fit in SRAM there";
	if (base < CALL_STACK)
		return "load address over the tool's own scratch SRAM";
	return NULL;
}

const char *swd_flash_check(uint32_t addr, uint32_t size)
{
	if (addr % SWD_FLASH_PAGE)
		return "address not at a page";
	if (addr < SWD_FLASH_FIRST)
		return "address inside the boot loader";
	if (!size || size > SWD_FLASH_SIZE - addr || addr >= SWD_FLASH_SIZE)
		return "image beyond the end of flash";
	return NULL;
}

/* Runs a boot ROM helper on the halted core and gives its r0. active
 * stays set while the helper may still be running: a link that failed
 * meanwhile, or a helper that took too long. */
static int rom_call(const struct swd_link *l, uint32_t fn, const uint32_t args[4], uint32_t *ret,
		    bool *active)
{
	if (fn != ROM_PAGE_ERASE && fn != ROM_PROGRAM_MAIN)
		return SWD_ERR_REFUSED;
	if (!swd_is_halted(l) || swd_write(l, BKPT_ADDR, BKPT_WORD))
		return SWD_ERR_LINK;
	for (unsigned r = 0; r < 4; r++)
		if (swd_reg_write(l, r, args[r]))
			return SWD_ERR_LINK;
	if (swd_reg_write(l, REG_MSP, CALL_STACK) || swd_reg_write(l, REG_SP, CALL_STACK) ||
	    swd_reg_write(l, REG_LR, BKPT_ADDR | 1) || swd_reg_write(l, REG_XPSR, XPSR_THUMB) ||
	    swd_reg_write(l, REG_PC, fn & ~1u))
		return SWD_ERR_LINK;
	*active = true;
	if (release(l, true) || wait_halt(l, CALL_TIMEOUT_US))
		return SWD_ERR_IN_ROM;
	*active = false;
	uint32_t pc;
	if (swd_reg_read(l, REG_PC, &pc) || pc != BKPT_ADDR)
		return SWD_ERR_LINK;
	return swd_reg_read(l, 0, ret);
}

int swd_ram_run(const struct swd_link *l, const uint8_t *img, uint32_t size, uint32_t base)
{
	if (swd_ram_check(base, size) || swd_image_check(img, size, base))
		return SWD_ERR_REFUSED;
	if (swd_take(l))
		return SWD_ERR_TAKE;
	uint32_t words = (size + 3) / 4;
	for (uint32_t i = 0; i < words; i++) {
		uint8_t w[4] = { 0 };
		memcpy(w, img + 4 * i, size - 4 * i < 4 ? size - 4 * i : 4);
		if (swd_write(l, base + 4 * i, word_at(w)))
			return SWD_ERR_LOAD;
	}
	for (uint32_t i = 0; i < words; i++) {
		uint32_t v;
		uint8_t w[4] = { 0 };
		memcpy(w, img + 4 * i, size - 4 * i < 4 ? size - 4 * i : 4);
		if (swd_read(l, base + 4 * i, &v) || v != word_at(w))
			return SWD_ERR_VERIFY;
	}
	/* The vendor's core was stopped anywhere, maybe in a handler: its
	 * active and pending exceptions, its tick and its lazy FPU frame are
	 * dropped, and the image starts with interrupts masked. */
	uint32_t fpccr;
	if (swd_write(l, AIRCR, AIRCR_CLRACTIVE) || swd_write(l, SYST_CSR, 0) ||
	    swd_write(l, ICSR, ICSR_PENDCLR) || swd_write(l, NVIC_ICPR0, ~0u) ||
	    swd_read(l, FPCCR, &fpccr) || swd_write(l, FPCCR, fpccr & ~FPCCR_LSPACT))
		return SWD_ERR_START;
	uint32_t sp = word_at(img), pc = word_at(img + 4);
	if (vector_catch(l, 0, VC_FAULTS) || swd_write(l, VTOR, base) ||
	    swd_reg_write(l, REG_MSP, sp) || swd_reg_write(l, REG_SP, sp) ||
	    swd_reg_write(l, REG_XPSR, XPSR_THUMB) || swd_reg_write(l, REG_PC, pc & ~1u) ||
	    swd_reg_write(l, REG_SPECIAL, 1))
		return SWD_ERR_START;
	return release(l, false) ? SWD_ERR_START : SWD_OK;
}

static enum swd_error erase(struct swd_flash *f, uint32_t dst)
{
	if (swd_flash_check(dst, SWD_FLASH_PAGE))
		return SWD_ERR_ERASE;
	uint32_t args[4] = { PROGRAM_KEY, dst / FLASH_INSTANCE,
			     dst % FLASH_INSTANCE / SWD_FLASH_PAGE, 0 },
		 ret = 1;
	return rom_call(f->link, ROM_PAGE_ERASE, args, &ret, &f->rom_active) || ret ?
		       SWD_ERR_ERASE :
		       SWD_OK;
}

static bool blank(const uint8_t *p, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		if (p[i] != 0xff)
			return false;
	return true;
}

/* Programs an erased page from the image and reads it back; a page of
 * the image that is all erased bytes is only read back. There is one
 * page buffer in SRAM: the boot ROM reads a word past its end. */
static enum swd_error program(struct swd_flash *f, uint32_t dst, const uint8_t *src, uint32_t n)
{
	static uint32_t page[SWD_FLASH_PAGE / 4], back[SWD_FLASH_PAGE / 4];
	if (swd_flash_check(dst, SWD_FLASH_PAGE) || n > SWD_FLASH_PAGE)
		return SWD_ERR_PROGRAM;
	memset(page, 0xff, sizeof page);
	memcpy(page, src, n);
	if (!blank(src, n)) {
		if (swd_write_block(f->link, PAGE_BUF, page, SWD_FLASH_PAGE / 4))
			return SWD_ERR_PROGRAM;
		uint32_t args[4] = { PROGRAM_KEY, PAGE_BUF, dst, SWD_FLASH_PAGE / 4 }, ret = 1;
		if (rom_call(f->link, ROM_PROGRAM_MAIN, args, &ret, &f->rom_active) || ret)
			return SWD_ERR_PROGRAM;
	}
	if (swd_read_block(f->link, dst, back, SWD_FLASH_PAGE / 4) ||
	    memcmp(page, back, sizeof page))
		return SWD_ERR_VERIFY;
	return SWD_OK;
}

/* A helper that may still be running is waited for, then stopped. */
static void settle(struct swd_flash *f)
{
	if (f->rom_active && wait_halt(f->link, CALL_TIMEOUT_US))
		swd_halt(f->link);
	f->rom_active = false;
}

static int flash_failed(struct swd_flash *f, enum swd_error error)
{
	settle(f);
	f->phase = SWD_FLASH_FAILED;
	return f->error = error;
}

int swd_flash_begin(struct swd_flash *f, const struct swd_link *l, uint32_t addr,
		    const uint8_t *img, uint32_t size)
{
	*f = (struct swd_flash){ .link = l, .img = img, .addr = addr, .size = size };
	if (swd_flash_check(addr, size) ||
	    (addr == SWD_FLASH_FIRST && swd_image_check(img, size, addr)))
		return f->error = SWD_ERR_REFUSED;
	if (swd_take(l))
		return f->error = SWD_ERR_TAKE;
	if (park_setup(l))
		return flash_failed(f, SWD_ERR_PARK);
	enum swd_error r = erase(f, addr);
	if (r)
		return flash_failed(f, r);
	f->off = SWD_FLASH_PAGE;
	f->phase = SWD_FLASH_WRITING;
	return SWD_OK;
}

/* The first page, with the vector table, is erased first and programmed
 * last, so that a flash that stops anywhere leaves no vectors into a mix
 * of two images; one that fails programming it erases it again. */
int swd_flash_step(struct swd_flash *f)
{
	if (f->phase != SWD_FLASH_WRITING)
		return f->error;
	enum swd_error r;
	if (f->off < f->size) {
		uint32_t n = f->size - f->off < SWD_FLASH_PAGE ? f->size - f->off : SWD_FLASH_PAGE;
		if (!(r = erase(f, f->addr + f->off)))
			r = program(f, f->addr + f->off, f->img + f->off, n);
		f->off += SWD_FLASH_PAGE;
	} else {
		uint32_t first = f->size < SWD_FLASH_PAGE ? f->size : SWD_FLASH_PAGE;
		if ((r = program(f, f->addr, f->img, first))) {
			settle(f);
			erase(f, f->addr);
		}
		f->off = f->size;
		if (!r) {
			f->phase = SWD_FLASH_DONE;
			return SWD_OK;
		}
	}
	return r ? flash_failed(f, r) : 1;
}

uint32_t swd_flash_get_done(const struct swd_flash *flash)
{
	if (flash->phase == SWD_FLASH_DONE)
		return flash->size;
	if (flash->off < SWD_FLASH_PAGE)
		return 0;
	return flash->off - SWD_FLASH_PAGE < flash->size ? flash->off - SWD_FLASH_PAGE :
							   flash->size;
}

int swd_flash_finish(struct swd_flash *f)
{
	int ret;
	while ((ret = swd_flash_step(f)) > 0)
		;
	return ret;
}

int swd_flash_abort(struct swd_flash *f)
{
	settle(f);
	if (f->phase == SWD_FLASH_UNTOUCHED || f->phase == SWD_FLASH_DONE)
		return 0;
	if (f->phase == SWD_FLASH_WRITING)
		flash_failed(f, SWD_ERR_STOPPED);
	return swd_park(f->link);
}

int swd_flash(const struct swd_link *l, uint32_t addr, const uint8_t *img, uint32_t size,
	      bool (*progress)(uint32_t done, uint32_t total))
{
	struct swd_flash f;
	int ret = swd_flash_begin(&f, l, addr, img, size);
	while (!ret && (ret = swd_flash_step(&f)) > 0) {
		if (progress && !progress(swd_flash_get_done(&f), size)) {
			swd_flash_abort(&f);
			return SWD_ERR_STOPPED;
		}
		ret = 0;
	}
	if (!ret && progress)
		progress(size, size);
	return ret;
}

/* The core runs on unmasked and without vector catches, debug is turned
 * off and the link drops its power requests: a firmware that saw debug
 * on stays out of deep sleep. */
int swd_end(const struct swd_link *l)
{
	uint32_t v;
	int ret = swd_read(l, DHCSR, &v);
	if (!ret && (v & C_MASKINTS)) {
		if (v & S_HALT)
			ret = swd_write(l, DHCSR, DBGKEY | C_DEBUGEN | C_HALT);
		else
			ret = swd_unmask(l);
	}
	if (vector_catch(l, 0, VC_CORERESET | VC_FAULTS))
		ret = SWD_ERR_LINK;
	if (swd_write(l, DHCSR, DBGKEY))
		ret = SWD_ERR_LINK;
	if (l->end)
		l->end(l->ctx);
	return ret ? SWD_ERR_LINK : 0;
}
