/* The app checks the BG's firmware and writes it into the BG over the same
 * SPI bus that we talk to the BG on afterwards, so nothing else may use
 * that bus meanwhile. */
#include <errno.h>
#include <string.h>
#include "asteroid.h"
#include "lib/inflate.h"
#include "log.h"
#include "soc/mmu.h"
#include "soc/qcom/bg_image.h"
#include "soc/qcom/bg_pil.h"
#include "soc/qcom/bgcom.h"
#include "soc/qcom/mdt.h"
#include "soc/qcom/qseecom.h"
#include "storage/emmc.h"

#define APP_NAME "bgapp"
#define STAGE    "bg  "

/* The memory shared with the secure world. */
#define NAME_OFFSET     0x00000
#define REQUEST_OFFSET  0x01000
#define HEADERS_OFFSET  0x02000
#define HEADERS_SIZE    0x02000
#define JOINED_OFFSET   0x10000
#define JOINED_SIZE     0x70000
#define FILE_OFFSET     0x80000
#define FILE_SIZE       0x80000
#define FIRMWARE_OFFSET 0x100000
#define FIRMWARE_SIZE   0x100000
#define MESSAGE_ALIGN   64u
#define ALIGNED(length) (((uint32_t)(length) + MESSAGE_ALIGN - 1) & ~(MESSAGE_ALIGN - 1))
#define IMAGE_SEGMENT   2

/* The crypto engine the secure world checks the app with, at 80 MHz from
 * GPLL0, and its three branch votes. */
#define CRYPTO_CMD_RCGR GCC(0x16004)
#define CRYPTO_CFG_RCGR GCC(0x16008)
#define CRYPTO_CBCR     GCC(0x1601c)
#define BRANCH_ENA_VOTE GCC(0x45004)
#define CRYPTO_80MHZ    (1u << 8 | (2 * 10 - 1))
#define CRYPTO_VOTES    7u
#define CBCR_OFF        BIT(31)

enum bg_command {
	COMMAND_LOAD_IMAGE = 1,
	COMMAND_CHECK_HEADERS = 2,
	COMMAND_CONTINUE_LOAD = 3,
	COMMAND_GET_VERSION = 4,
};

/* The BG waits for its memory to be saved after a crash. */
#define STATUS_CRASHED (-2)
#define INFO_MAX       100

#define PIN_BG_READY     44
#define PIN_BG_CRASHED   72
#define PIN_AP_RUNNING   61
#define PIN_AP_CRASHED   62
#define PIN_CROWN_SUPPLY 40
#define CROWN_SUPPLY_MS  50
#define READY_WAIT_MS    3000
#define READY_POLL_MS    5
#define RESET_PULSE_MS   50

/* GPIO 5 of the PM660 is the BG's reset, active low. */
#define RESET_PIN_BASE 0x0c400
#define PIN_SUBTYPE    0x05
#define PIN_MODE       0x40
#define PIN_OUTPUT     0x44
#define PIN_ENABLE     0x46
#define SUBTYPE_LV     0x10
#define SUBTYPE_MV     0x11
#define MODE_OUTPUT    1
#define OUTPUT_HIGH    BIT(7)
#define PIN_ENABLED    BIT(7)

#define LDO_BASE(ldo) (0x14000u + ((ldo) - 1) * 0x100u)
#define LDO_ENABLE    0x46
#define LDO_ENABLED   BIT(7)

struct bg_request {
	uint32_t command, address, size;
};

struct bg_response {
	uint32_t command, info_len;
	int32_t status;
	uint32_t info[INFO_MAX];
};

/* The app ignores a request or response that is any smaller. */
_Static_assert(sizeof(struct bg_request) == 12 && sizeof(struct bg_response) == 412,
	       "BG messages have the wrong size");
_Static_assert(FILE_OFFSET + FILE_SIZE <= FIRMWARE_OFFSET &&
		       FIRMWARE_OFFSET + FIRMWARE_SIZE <= QSEE_MEM_SIZE,
	       "BG buffers overlap or are outside their memory");

static bool memory_mapped;

static uint8_t *shared(uint32_t offset)
{
	return (uint8_t *)(uintptr_t)QSEE_MEM_BASE + offset;
}

static void map_memory(void)
{
	if (memory_mapped)
		return;
	mmu_map_now(QSEE_MEM_BASE, QSEE_MEM_BASE + QSEE_MEM_SIZE, QSEE_MEM_BASE + phys_offset,
		    MMU_RAM_UNCACHED);
	dcache_clean_invalidate_range(shared(0), QSEE_MEM_SIZE);
	memory_mapped = true;
}

static int report(const char *what, int error)
{
	if (error)
		log_printf("bg: %s failed (%d)\n", what, error);
	return error;
}

/* Which votes were not there before, or -ETIMEDOUT. */
static int crypto_enable(void)
{
	uint32_t votes = readl(BRANCH_ENA_VOTE);
	/* A running clock may have another user, so its rate stays. */
	if ((votes & CRYPTO_VOTES) != CRYPTO_VOTES) {
		writel(CRYPTO_80MHZ, CRYPTO_CFG_RCGR);
		writel(readl(CRYPTO_CMD_RCGR) | BIT(0), CRYPTO_CMD_RCGR);
		if (!reg_wait(CRYPTO_CMD_RCGR, BIT(0), 0, 1000))
			return -ETIMEDOUT;
	}
	writel(votes | CRYPTO_VOTES, BRANCH_ENA_VOTE);
	if (!reg_wait(CRYPTO_CBCR, CBCR_OFF, 0, 1000)) {
		writel(votes, BRANCH_ENA_VOTE);
		return -ETIMEDOUT;
	}
	return (int)(CRYPTO_VOTES & ~votes);
}

/* A call that never ended may still use the engine. */
static void crypto_release(int votes, int call_result)
{
	if (call_result != -ETIMEDOUT)
		writel(readl(BRANCH_ENA_VOTE) & ~(uint32_t)votes, BRANCH_ENA_VOTE);
}

static int read_app(struct qsee_image *image)
{
	uint32_t first, count;
	int ret;
	if ((!emmc_get_card()->ready && (ret = emmc_init(true))) ||
	    (!emmc_part_get_count() && (ret = emmc_part_scan())) ||
	    (ret = emmc_part_find(APP_NAME, &first, &count)))
		return ret;
	if (count > FILE_SIZE / EMMC_BLOCK)
		return -EINVAL;
	ret = emmc_read(first, count, shared(FILE_OFFSET));
	if (!ret)
		ret = qsee_split_image(shared(FILE_OFFSET), count * EMMC_BLOCK, image);
	if (ret)
		return ret;
	if (image->image_len > JOINED_SIZE)
		return -ENOMEM;
	qsee_join_image(shared(FILE_OFFSET), image, shared(JOINED_OFFSET));
	return 0;
}

static int start_app(uint32_t *app_id)
{
	struct qsee_image image;
	int ret = report("lookup of the app",
			 qsee_find_app((char *)shared(NAME_OFFSET), APP_NAME, app_id));
	if (ret || *app_id)
		return ret;
	ret = report("reading the app", read_app(&image));
	if (ret)
		return ret;
	int votes = crypto_enable();
	if (votes < 0)
		return report("crypto clock", votes);
	ret = qsee_start_app(shared(JOINED_OFFSET), &image, app_id);
	crypto_release(votes, ret);
	return report("start of the app", ret);
}

static int report_answer(const char *what, int error, int32_t status)
{
	if (!error && status)
		log_printf("bg: %s refused (%ld)\n", what, (long)status);
	return !error && status ? -EIO : report(what, error);
}

static int send_command(uint32_t app_id, const struct bg_request *request, int32_t *status)
{
	struct qsee_message message = {
		.request = shared(REQUEST_OFFSET),
		.request_len = ALIGNED(sizeof *request),
		.response = shared(REQUEST_OFFSET + ALIGNED(sizeof *request)),
		.response_len = ALIGNED(sizeof(struct bg_response)),
	};
	struct bg_response response;
	memset(message.request, 0, message.request_len);
	memcpy(message.request, request, sizeof *request);
	memset(message.response, 0, message.response_len);
	int votes = crypto_enable();
	if (votes < 0)
		return votes;
	int ret = qsee_send(app_id, &message);
	crypto_release(votes, ret);
	if (ret)
		return ret;
	memcpy(&response, message.response, sizeof response);
	*status = response.status;
	return response.command == request->command ? 0 : -EIO;
}

static int unpack(uint32_t *headers_size, uint32_t *image_size)
{
	struct mdt_image image;
	size_t length;
	if (zlib_inflate(bg_image_headers, bg_image_headers_size, shared(HEADERS_OFFSET),
			 HEADERS_SIZE, &length))
		return -EINVAL;
	*headers_size = (uint32_t)length;
	int ret = mdt_parse(shared(HEADERS_OFFSET), *headers_size, FIRMWARE_SIZE, &image);
	if (ret)
		return ret;
	if (image.nsegs != 1 || image.seg[0].num != IMAGE_SEGMENT || image.seg[0].offset)
		return -EINVAL;
	memset(shared(FIRMWARE_OFFSET), 0, image.size);
	if (zlib_inflate(bg_image_code, bg_image_code_size, shared(FIRMWARE_OFFSET), image.size,
			 &length) ||
	    length != image.seg[0].filesz)
		return -EINVAL;
	*image_size = image.size;
	return 0;
}

static int check_rail(uint32_t ldo)
{
	uint8_t enable = 0;
	int ret = spmi_read(LDO_BASE(ldo) + LDO_ENABLE, &enable, 1);
	return ret ? ret : enable & LDO_ENABLED ? 0 : -EIO;
}

static int set_reset_pin(uint8_t output_level)
{
	const uint8_t mode = MODE_OUTPUT, enable = PIN_ENABLED;
	int ret = spmi_write(RESET_PIN_BASE + PIN_OUTPUT, &output_level, 1);
	if (!ret)
		ret = spmi_write(RESET_PIN_BASE + PIN_MODE, &mode, 1);
	return ret ? ret : spmi_write(RESET_PIN_BASE + PIN_ENABLE, &enable, 1);
}

static int reset_bg(void)
{
	uint8_t subtype;
	int ret = spmi_read(RESET_PIN_BASE + PIN_SUBTYPE, &subtype, 1);
	if (!ret && subtype != SUBTYPE_LV && subtype != SUBTYPE_MV)
		return -ENODEV;
	if (!ret)
		ret = set_reset_pin(OUTPUT_HIGH);
	delay_ms_fed(RESET_PULSE_MS);
	if (!ret)
		ret = set_reset_pin(0);
	delay_ms_fed(RESET_PULSE_MS);
	int released = set_reset_pin(OUTPUT_HIGH);
	delay_ms_fed(RESET_PULSE_MS);
	return ret ? ret : released;
}

static void set_output(unsigned pin, unsigned value)
{
	gpio_set(pin, value);
	gpio_config(pin, 0, GPIO_OUTPUT, GPIO_PULL_NONE, 2);
}

static int power_up(void)
{
	int ret = check_rail(3);
	if (!ret)
		ret = check_rail(9);
	if (ret)
		return ret;
	set_output(PIN_CROWN_SUPPLY, 1);
	delay_ms_fed(CROWN_SUPPLY_MS);
	gpio_config(PIN_BG_READY, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	gpio_config(PIN_BG_CRASHED, 0, GPIO_INPUT, GPIO_PULL_DOWN, 2);
	set_output(PIN_AP_CRASHED, 0);
	set_output(PIN_AP_RUNNING, 1);
	return reset_bg();
}

static int load_firmware(uint32_t app_id, uint32_t headers_size, uint32_t image_size)
{
	int32_t status = 0;
	struct bg_request request = { COMMAND_CHECK_HEADERS, dma_addr(shared(HEADERS_OFFSET)),
				      headers_size };
	int ret = send_command(app_id, &request, &status);
	ret = report_answer("check of the headers", ret, status);
	if (ret)
		return ret;
	request = (struct bg_request){ COMMAND_LOAD_IMAGE, dma_addr(shared(FIRMWARE_OFFSET)),
				       image_size };
	ret = send_command(app_id, &request, &status);
	if (!ret && status == STATUS_CRASHED) {
		request.command = COMMAND_CONTINUE_LOAD;
		ret = send_command(app_id, &request, &status);
	}
	ret = report_answer("load", ret, status);
	if (ret)
		return ret;
	/* As the vendor's kernel does, before the BG says that it is ready.
	 * Its answer does not matter. */
	request = (struct bg_request){ .command = COMMAND_GET_VERSION };
	(void)!send_command(app_id, &request, &status);
	return 0;
}

bool bg_pil_is_running(void)
{
	return gpio_get(PIN_BG_READY) && !gpio_get(PIN_BG_CRASHED);
}

static int wait_ready(void)
{
	uint32_t start_t = time_ms();
	while (!bg_pil_is_running()) {
		if (gpio_get(PIN_BG_CRASHED) || time_ms() - start_t >= READY_WAIT_MS)
			return -ETIMEDOUT;
		delay_ms_fed(READY_POLL_MS);
	}
	return 0;
}

int bg_pil_boot(void)
{
	uint32_t headers_size, image_size, app_id, start_t = time_ms();
	const char *previous = boot_get_previous_stage();
	if (!chip_is_429())
		return -ENODEV;
	if (previous && !strcmp(previous, STAGE)) {
		log_printf("bg: not started, the last boot stopped in it\n");
		return -ENODEV;
	}
	bgcom_close();
	map_memory();
	int ret = report("unpacking the firmware", unpack(&headers_size, &image_size));
	if (!ret)
		ret = report("power up", power_up());
	if (ret)
		return ret;
	boot_stage(BOOT_STAGE(STAGE));
	ret = start_app(&app_id);
	if (!ret)
		ret = load_firmware(app_id, headers_size, image_size);
	boot_stage(BOOT_STAGE("up  "));
	if (!ret)
		ret = report("wait for the BG", wait_ready());
	if (!ret)
		log_printf("bg: started in %lu ms\n", (unsigned long)(time_ms() - start_t));
	return ret;
}
