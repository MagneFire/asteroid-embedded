/* The BG's app on a faked secure world: how calls are passed, retried and
 * given up on, how the app's file is handed over, and how bgapp is asked to
 * start the BG. */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "soc/qcom/smccc.h"

static uint8_t test_memory[0x200000] __attribute__((aligned(4096)));

#undef QSEE_MEM_BASE
#define QSEE_MEM_BASE ((uintptr_t)test_memory)
#include "soc/qcom/bg_pil.c"
#include "check.h"

#define VOTE_REGISTER  0x45004u
#define FILE_BLOCKS    512u
#define PHDRS          7
#define APP_IMAGE_SIZE 51478
#define APP_MDT_SIZE   6940

const struct qcom_chip chip_429, chip_other;
const struct qcom_chip *chip = &chip_429;
uint32_t phys_offset = 0x80000000;

/* bgapp's program headers: offset, file size, flags. */
static const uint32_t segments[PHDRS][3] = {
	{ 0x0000, 0x0114, 0x07000000 }, { 0x1000, 0x1a08, 0x02200000 }, { 0x3000, 0x7ad6, 5 },
	{ 0xaae0, 0x1610, 6 },          { 0xcf00, 0x0088, 6 },          { 0xdf00, 0x0058, 6 },
	{ 0xef00, 0x0118, 4 },
};

static uint8_t app_file[FILE_BLOCKS * EMMC_BLOCK];

static uint32_t now, vote_bits, votes_in_call;
static unsigned delays, smcs, interruptions, busy_answers, maps;
static bool interrupted_forever, clock_stays_off, app_loaded, partition_missing;
static uint32_t start_result, send_result;
static int32_t version_status;
static uint32_t first_regs[7], last_regs[7], extra_words[7];
static char said[8192];

/* The BG's headers: offset, address, file size, memory size, flags. */
#define BG_PHDRS        3
#define BG_HEADERS_SIZE 6684
#define BG_IMAGE_SIZE   66004
#define BG_REGION_SIZE  0x11000
static const uint32_t bg_segments[BG_PHDRS][6] = {
	{ 0, 0x0000, 0, 0x94, 0, 0x07000000 },
	{ 0, 0x1000, 0x80011000, 0x1988, 0x2000, 0x02200000 },
	{ 1, 0x3000, 0x80000000, BG_IMAGE_SIZE, BG_IMAGE_SIZE, 0x08000000 },
};
static uint8_t bg_headers[BG_HEADERS_SIZE];
static bool headers_broken, image_short, never_ready, bg_crashed;
static const char *previous_stage;
static uint32_t stage;
const uint8_t bg_image_headers[1], bg_image_code[1];
const uint32_t bg_image_headers_size = 1, bg_image_code_size = 1;
static int32_t auth_status, load_status, continue_status;
static uint8_t rails_enabled, pin_subtype;
static unsigned bg_command_count, reset_count;
static uint32_t bg_commands[8];
static uint8_t reset_levels[8];
static uint32_t ready_t;
static uint32_t crown_supply_t;

uint32_t time_ms(void)
{
	return now;
}

uint32_t time_us(void)
{
	return now += 100;
}

void delay_ms(uint32_t duration_ms)
{
	delays++;
	now += duration_ms;
}

void dsb(void)
{
}

void dmb(void)
{
}

uint32_t readl(uint32_t addr)
{
	if (addr == VOTE_REGISTER)
		return vote_bits;
	return addr == 0x1601c && clock_stays_off ? CBCR_OFF : 0;
}

void writel(uint32_t value, uint32_t addr)
{
	if (addr == VOTE_REGISTER)
		vote_bits = value;
}

void dcache_clean_invalidate_range(const void *addr, uint32_t size)
{
	/* The indirect arguments are what is cleaned just before a call. */
	if (size == 64)
		memcpy(extra_words, addr, sizeof extra_words);
}

void mmu_map_now(uint32_t start, uint32_t end, uint32_t phys, uint32_t attr)
{
	CHECK(end - start == QSEE_MEM_SIZE && phys == start + phys_offset);
	CHECK(attr == MMU_RAM_UNCACHED);
	maps++;
}

void log_printf(const char *fmt, ...)
{
	size_t used = strlen(said);
	va_list args;
	va_start(args, fmt);
	vsnprintf(said + used, sizeof said - used, fmt, args);
	va_end(args);
}

void boot_stage(uint32_t tag)
{
	stage = tag;
}

const char *boot_get_previous_stage(void)
{
	return previous_stage;
}

const struct emmc_info *emmc_get_card(void)
{
	static const struct emmc_info card = { .ready = true };
	return &card;
}

int emmc_init(bool fast)
{
	(void)fast;
	return 0;
}

unsigned emmc_part_get_count(void)
{
	return 1;
}

int emmc_part_scan(void)
{
	return 0;
}

int emmc_part_find(const char *name, uint32_t *first, uint32_t *count)
{
	CHECK(!strcmp(name, "bgapp"));
	*first = 1000;
	*count = FILE_BLOCKS;
	return partition_missing ? -ENODEV : 0;
}

int emmc_read(uint32_t lba, uint32_t count, void *buf)
{
	CHECK(lba == 1000 && count == FILE_BLOCKS);
	memcpy(buf, app_file, sizeof app_file);
	return 0;
}

static uint8_t *from_phys(uint32_t phys)
{
	return test_memory + (phys - dma_addr(test_memory));
}

static void answer(uint32_t regs[7], uint32_t result, uint32_t type, uint32_t data)
{
	regs[0] = 0;
	regs[1] = result;
	regs[2] = type;
	regs[3] = data;
}

int zlib_inflate(const uint8_t *in_buf, size_t in_len, uint8_t *out, size_t out_cap,
		 size_t *out_len)
{
	CHECK(in_len == 1);
	if (in_buf == bg_image_headers) {
		CHECK(out_cap >= BG_HEADERS_SIZE);
		memcpy(out, bg_headers, BG_HEADERS_SIZE);
		*out_len = BG_HEADERS_SIZE;
		return headers_broken ? INFLATE_E_CORRUPT : 0;
	}
	CHECK(in_buf == bg_image_code && out_cap == BG_REGION_SIZE);
	memset(out, 0xa5, BG_IMAGE_SIZE);
	*out_len = BG_IMAGE_SIZE - image_short;
	return 0;
}

int spmi_read(uint32_t addr, uint8_t *buf, unsigned len)
{
	switch (addr) {
	case 0x14246:
	case 0x14846:
		*buf = rails_enabled & (addr == 0x14246 ? 1 : 2) ? 0x80 : 0;
		return 0;
	case 0xc405:
		*buf = pin_subtype;
		return 0;
	default:
		CHECKF(false, "read of %lx", (unsigned long)addr);
		return -EIO;
	}
}

int spmi_write(uint32_t addr, const uint8_t *buf, unsigned len)
{
	CHECK(len == 1);
	if (addr == 0xc444)
		reset_levels[reset_count++ % ARRAY_SIZE(reset_levels)] = *buf;
	else
		CHECK((addr == 0xc440 && *buf == 1) || (addr == 0xc446 && *buf == 0x80));
	return 0;
}

unsigned gpio_get(unsigned gpio)
{
	return gpio == 72 ? bg_crashed : gpio == 44 && ready_t && now >= ready_t;
}

void gpio_set(unsigned gpio, unsigned value)
{
	CHECK((gpio == 61 && value == 1) || (gpio == 62 && !value) || (gpio == 40 && value == 1));
	if (gpio == 40)
		crown_supply_t = now;
}

void bgcom_close(void)
{
}

static int32_t answer_load(const struct bg_request *request)
{
	switch (request->command) {
	case 2:
		CHECK(request->size == BG_HEADERS_SIZE);
		CHECK(!memcmp(from_phys(request->address), bg_headers, BG_HEADERS_SIZE));
		return auth_status;
	case 1:
	case 3: {
		const uint8_t *image = from_phys(request->address);
		CHECK(request->size == BG_REGION_SIZE && !(request->address & 0xfff));
		CHECK(image[0] == 0xa5 && image[BG_IMAGE_SIZE - 1] == 0xa5 &&
		      !image[BG_IMAGE_SIZE]);
		int32_t status = request->command == 1 ? load_status : continue_status;
		if (!status && !never_ready)
			ready_t = now + 300;
		return status;
	}
	default:
		CHECK(request->command == 4 && !request->address && !request->size);
		return version_status;
	}
}

static void answer_command(uint32_t regs[7])
{
	static const uint8_t padding[64 - sizeof(struct bg_request)];
	struct bg_request request;
	CHECK(regs[1] == 0x885 && regs[2] == 7 && regs[4] == 64 && stage == BOOT_STAGE("bg  "));
	CHECK(regs[3] == dma_addr(test_memory) + REQUEST_OFFSET);
	CHECK(extra_words[0] == regs[3] + 64 && extra_words[1] == 448 && !extra_words[2]);
	memcpy(&request, from_phys(regs[3]), sizeof request);
	CHECK(!memcmp(from_phys(regs[3]) + sizeof request, padding, sizeof padding));
	bg_commands[bg_command_count++ % ARRAY_SIZE(bg_commands)] = request.command;
	uint32_t response[11] = { request.command, request.command == 4 ? 8 : 0,
				  (uint32_t)answer_load(&request) };
	memcpy(&response[3], "hoki-mcu", sizeof "hoki-mcu");
	memcpy(from_phys(extra_words[0]), response, sizeof response);
	votes_in_call = vote_bits;
	answer(regs, send_result, 0, 0);
}

void smccc_smc(uint32_t regs[7])
{
	smcs++;
	now += 10;
	if (regs[0] != 1)
		memcpy(first_regs, regs, sizeof first_regs);
	memcpy(last_regs, regs, sizeof last_regs);
	if (interrupted_forever || interruptions) {
		if (interruptions)
			interruptions--;
		regs[0] = 1;
		regs[6] = 0x5e5510;
		return;
	}
	if (busy_answers) {
		busy_answers--;
		regs[0] = (uint32_t)-12;
		return;
	}
	switch (first_regs[0]) {
	case 0x32000103:
		CHECK(regs[1] == 0x22 && regs[3] == 5);
		CHECK(!strcmp((char *)from_phys(regs[2]), "bgapp"));
		answer(regs, app_loaded ? 0 : ~0u, 0xee01, app_loaded ? 7 : 0);
		break;
	case 0x32000101:
		CHECK(regs[1] == 3 && regs[2] == APP_MDT_SIZE && regs[3] == APP_IMAGE_SIZE);
		CHECK(regs[4] == dma_addr(test_memory) + JOINED_OFFSET);
		votes_in_call = vote_bits;
		app_loaded = !start_result;
		answer(regs, start_result, 0xee01, 7);
		break;
	case 0x30000001:
		answer_command(regs);
		break;
	default:
		answer(regs, 11, 22, 33);
	}
}

static void put32(uint8_t *out, uint32_t value)
{
	for (unsigned i = 0; i < 4; i++)
		out[i] = (uint8_t)(value >> 8 * i);
}

static void build_file(void)
{
	for (size_t i = 0; i < sizeof app_file; i++)
		app_file[i] = (uint8_t)(i * 7 + i / 256);
	memset(app_file, 0, 0x114);
	memcpy(app_file,
	       "\x7f"
	       "ELF\x01\x01\x01",
	       7);
	put32(app_file + 28, 52);
	app_file[42] = 32;
	app_file[44] = PHDRS;
	for (unsigned i = 0; i < PHDRS; i++) {
		uint8_t *header = app_file + 52 + i * 32;
		put32(header, i >= 2);
		put32(header + 4, segments[i][0]);
		put32(header + 16, segments[i][1]);
		put32(header + 20, segments[i][1]);
		put32(header + 24, segments[i][2]);
	}
}

static void build_firmware(void)
{
	memcpy(bg_headers,
	       "\x7f"
	       "ELF\x01\x01\x01",
	       7);
	put32(bg_headers + 28, 52);
	bg_headers[42] = 32;
	bg_headers[44] = BG_PHDRS;
	for (unsigned i = 0; i < BG_PHDRS; i++) {
		uint8_t *header = bg_headers + 52 + i * 32;
		put32(header, bg_segments[i][0]);
		put32(header + 4, bg_segments[i][1]);
		for (unsigned j = 0; j < 4; j++)
			put32(header + 12 + 4 * j, bg_segments[i][2 + j]);
	}
}

static struct smccc_request make_request(unsigned count)
{
	struct smccc_request request = { .function = 0x32000999, .arg_count = count };
	for (unsigned i = 0; i < count && i < SMCCC_ARGS_MAX; i++)
		request.args[i] = (struct smccc_arg){ 100 + i, (enum smccc_arg_type)(i % 4) };
	return request;
}

static void test_registers(void)
{
	struct smccc_request request = make_request(2);
	CHECK(!smccc_call(&request));
	CHECK(first_regs[0] == 0x32000999 && first_regs[1] == 0x42);
	CHECK(first_regs[2] == 100 && first_regs[3] == 101 && !first_regs[4] && !first_regs[5]);
	CHECK(!request.status && request.results[0] == 11 && request.results[1] == 22 &&
	      request.results[2] == 33);

	/* The fourth still goes in a register. */
	request = make_request(4);
	CHECK(!smccc_call(&request));
	CHECK(first_regs[1] == 0xe44 && first_regs[4] == 102 && first_regs[5] == 103);

	memset(extra_words, 0xff, sizeof extra_words);
	request = make_request(5);
	CHECK(!smccc_call(&request));
	CHECK(first_regs[1] == 0xe45 && first_regs[4] == 102 && first_regs[5] != 103);
	CHECK(extra_words[0] == 103 && extra_words[1] == 104 && !extra_words[2] && !extra_words[6]);

	request = make_request(10);
	CHECK(!smccc_call(&request));
	CHECK(first_regs[1] == 0x4e4e4a);
	CHECK(extra_words[0] == 103 && extra_words[6] == 109);

	unsigned before = smcs;
	request = make_request(11);
	CHECK(smccc_call(&request) == -EINVAL && smcs == before);
}

static void test_retries(void)
{
	struct smccc_request request = make_request(2);
	smcs = delays = 0;
	interruptions = 3;
	CHECK(!smccc_call(&request) && smcs == 4 && !delays);
	/* Resumed with what came back, not with the request. */
	CHECK(last_regs[0] == 1 && last_regs[2] == 100 && last_regs[6] == 0x5e5510);

	smcs = 0;
	busy_answers = 2;
	CHECK(!smccc_call(&request) && smcs == 3 && delays == 2);
	CHECK(last_regs[0] == 0x32000999 && last_regs[2] == 100 && !last_regs[6]);

	smcs = delays = 0;
	busy_answers = 1000;
	CHECK(smccc_call(&request) == -EBUSY && smcs == 68 && delays == 67);
	CHECK(request.status == -12);
	busy_answers = 0;
	CHECK(!smccc_call(&request));
}

static void test_split(void)
{
	static uint8_t joined[APP_IMAGE_SIZE];
	struct qsee_image image;
	CHECK(!qsee_split_image(app_file, sizeof app_file, &image));
	CHECK(image.mdt_len == APP_MDT_SIZE && image.image_len == APP_IMAGE_SIZE);
	CHECK(image.piece_count == PHDRS + 2);
	qsee_join_image(app_file, &image, joined);
	CHECK(!memcmp(joined, app_file, 0x114));
	CHECK(!memcmp(joined + 0x114, app_file + 0x1000, 0x1a08));
	CHECK(!memcmp(joined + APP_MDT_SIZE, joined, APP_MDT_SIZE));
	CHECK(!memcmp(joined + 2 * APP_MDT_SIZE, app_file + 0x3000, 0x7ad6));
	CHECK(!memcmp(joined + APP_IMAGE_SIZE - 0x118, app_file + 0xef00, 0x118));

	CHECK(qsee_split_image(app_file, 51, &image) == -EINVAL);
	CHECK(qsee_split_image(app_file, 0x113, &image) == -EINVAL);
	/* The last segment ends where the file does, or a byte later. */
	CHECK(!qsee_split_image(app_file, 0xf018, &image));
	CHECK(qsee_split_image(app_file, 0xf017, &image) == -EINVAL);

	static const struct {
		uint32_t offset;
		uint8_t value;
	} broken[] = {
		{ 0, 0 },                   /* not ELF */
		{ 4, 2 },                   /* 64-bit */
		{ 42, 56 },                 /* size of a program header */
		{ 44, 2 },                  /* nothing but the headers and hash table */
		{ 44, 17 },                 /* too many segments */
		{ 52 + 16, 0 },             /* size of the headers */
		{ 52 + 32 + 27, 0 },        /* no hash table */
		{ 52 + 2 * 32 + 7, 0xff },  /* offset past the end */
		{ 52 + 2 * 32 + 19, 0xff }, /* size past the end */
	};

	for (unsigned i = 0; i < ARRAY_SIZE(broken); i++) {
		uint8_t before = app_file[broken[i].offset];
		app_file[broken[i].offset] = broken[i].value;
		CHECKF(qsee_split_image(app_file, sizeof app_file, &image) == -EINVAL, "case %u",
		       i);
		app_file[broken[i].offset] = before;
	}
}

static bool has_asked(const uint32_t *wanted, unsigned count)
{
	return bg_command_count == count && !memcmp(bg_commands, wanted, count * sizeof *wanted);
}

static int boot(void)
{
	smcs = bg_command_count = reset_count = 0;
	said[0] = 0;
	ready_t = votes_in_call = 0;
	stage = BOOT_STAGE("up  ");
	int ret = bg_pil_boot();
	CHECK(stage == BOOT_STAGE("up  "));
	return ret;
}

static void test_not_tried(void)
{
	chip = &chip_other;
	CHECK(boot() == -ENODEV && !smcs && !maps);
	chip = &chip_429;
	previous_stage = "bg  ";
	CHECK(boot() == -ENODEV && !smcs && !maps && strstr(said, "stopped in it"));
	previous_stage = "wdt ";
	headers_broken = true;
	CHECK(boot() == -EINVAL && !smcs && !reset_count);
	headers_broken = false;
	image_short = true;
	CHECK(boot() == -EINVAL && !smcs && !reset_count);
	image_short = false;
	pin_subtype = 1;
	CHECK(boot() == -ENODEV && !smcs && !reset_count);
	pin_subtype = 0x10;
	for (rails_enabled = 0; rails_enabled < 3; rails_enabled++)
		CHECK(boot() == -EIO && !smcs && !reset_count);
	previous_stage = NULL;
}

static void test_app(void)
{
	partition_missing = true;
	CHECK(boot() == -ENODEV && smcs == 1 && !app_loaded);
	partition_missing = false;
	clock_stays_off = true;
	CHECK(boot() == -ETIMEDOUT && smcs == 1 && !app_loaded && !vote_bits);
	clock_stays_off = false;
	start_result = ~0u;
	CHECK(boot() == -EIO && smcs == 2 && !app_loaded && !vote_bits);
	start_result = 0;
}

static void test_boot(void)
{
	/* One of the crypto votes and another clock's are someone else's. */
	vote_bits = 0x402;
	CHECK(!boot() && app_loaded && maps == 1 && bg_pil_is_running());
	CHECK(!memcmp(test_memory + JOINED_OFFSET + APP_MDT_SIZE, app_file, 0x114));
	CHECK(crown_supply_t && reset_count == 3 &&
	      !memcmp(reset_levels, (uint8_t[]){ 0x80, 0, 0x80 }, 3));
	CHECK(has_asked((uint32_t[]){ 2, 1, 4 }, 3) && votes_in_call == 0x407 &&
	      vote_bits == 0x402);

	/* A crashed BG goes on. */
	load_status = -2;
	CHECK(!boot() && has_asked((uint32_t[]){ 2, 1, 3, 4 }, 4));
	load_status = 0;
	/* The version is only asked for as the vendor does. */
	version_status = -12;
	CHECK(!boot());
	version_status = 0;
}

static void test_refused(void)
{
	auth_status = -13;
	CHECK(boot() == -EIO && has_asked((uint32_t[]){ 2 }, 1) && strstr(said, "refused (-13)"));
	auth_status = 0;
	load_status = -11;
	CHECK(boot() == -EIO && has_asked((uint32_t[]){ 2, 1 }, 2));
	load_status = 0;

	never_ready = true;
	uint32_t start_t = now;
	CHECK(boot() == -ETIMEDOUT && now - start_t >= READY_WAIT_MS &&
	      now - start_t < READY_WAIT_MS + 1000);
	bg_crashed = true;
	start_t = now;
	CHECK(boot() == -ETIMEDOUT && now - start_t < 1000);
	bg_crashed = never_ready = false;
	CHECK(!bg_pil_is_running());
}

/* Last, as neither ends before a reboot. */
static void test_given_up(void)
{
	/* The app waits for a service. */
	send_result = 1;
	CHECK(boot() == -EIO && smcs == 2);
	CHECK(boot() == -EBUSY && !smcs);

	struct smccc_request request = make_request(2);
	uint32_t start_t = now;
	interrupted_forever = true;
	CHECK(smccc_call(&request) == -ETIMEDOUT && now - start_t >= 10000 &&
	      now - start_t < 10100);
	interrupted_forever = false;
	smcs = 0;
	CHECK(smccc_call(&request) == -EBUSY && !smcs);
}

int main(void)
{
	build_file();
	build_firmware();
	pin_subtype = 0x10;
	rails_enabled = 3;
	test_registers();
	test_retries();
	test_split();
	test_not_tried();
	test_app();
	test_boot();
	test_refused();
	test_given_up();
	printf("qseecom_test: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
