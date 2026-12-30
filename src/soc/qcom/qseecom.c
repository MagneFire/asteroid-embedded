#include <errno.h>
#include <string.h>
#include "asteroid.h"
#include "soc/mmu.h"
#include "soc/qcom/qseecom.h"
#include "soc/qcom/smccc.h"

#define APP_START  0x32000101u
#define APP_LOOKUP 0x32000103u
#define APP_SEND   0x30000001u

#define RESULT_SUCCESS    0u
#define RESULT_INCOMPLETE 1u
#define RESULT_BLOCKED    2u
#define RESULT_FAILURE    0xffffffffu
#define TYPE_APP_ID       0xee01u

#define EHDR_SIZE     52
#define PHDR_SIZE     32
#define SEGMENTS_MAX  (QSEE_PIECES_MAX - 2)
#define SEGMENT_HASH  2u
#define SEGMENT_PHDRS 7u

struct qsee_reply {
	uint32_t result, type, data;
};

static bool app_waiting;

static uint32_t read_le32(const uint8_t *from)
{
	return (uint32_t)from[0] | (uint32_t)from[1] << 8 | (uint32_t)from[2] << 16 |
	       (uint32_t)from[3] << 24;
}

static uint32_t read_le16(const uint8_t *from)
{
	return (uint32_t)from[0] | (uint32_t)from[1] << 8;
}

static void add_piece(struct qsee_image *image, uint32_t offset, uint32_t size)
{
	image->pieces[image->piece_count].offset = offset;
	image->pieces[image->piece_count++].size = size;
	image->image_len += size;
}

int qsee_split_image(const uint8_t *elf, uint32_t elf_size, struct qsee_image *image)
{
	static const uint8_t ident[] = { 0x7f, 'E', 'L', 'F', 1, 1 };
	memset(image, 0, sizeof *image);
	if (elf_size < EHDR_SIZE || memcmp(elf, ident, sizeof ident) != 0)
		return -EINVAL;
	uint32_t segments = read_le16(elf + 44);
	uint32_t headers_size = EHDR_SIZE + segments * PHDR_SIZE;
	if (read_le32(elf + 28) != EHDR_SIZE || read_le16(elf + 42) != PHDR_SIZE || segments < 3 ||
	    segments > SEGMENTS_MAX || headers_size > elf_size)
		return -EINVAL;
	for (uint32_t pass = 0; pass < 2; pass++) {
		/* The first two are the .mdt file, so they come twice. */
		uint32_t count = pass ? segments : 2;
		for (uint32_t i = 0; i < count; i++) {
			const uint8_t *header = elf + EHDR_SIZE + i * PHDR_SIZE;
			uint32_t offset = read_le32(header + 4), size = read_le32(header + 16);
			uint32_t kind = read_le32(header + 24) >> 24 & 7;
			if (offset > elf_size || size > elf_size - offset ||
			    (i == 0 && (kind != SEGMENT_PHDRS || offset || size != headers_size)) ||
			    (i == 1 && (kind != SEGMENT_HASH || !size)))
				return -EINVAL;
			add_piece(image, offset, size);
		}
		if (!pass)
			image->mdt_len = image->image_len;
	}
	return 0;
}

void qsee_join_image(const uint8_t *elf, const struct qsee_image *image, uint8_t *out)
{
	for (unsigned i = 0; i < image->piece_count; i++) {
		memcpy(out, elf + image->pieces[i].offset, image->pieces[i].size);
		out += image->pieces[i].size;
	}
}

static int call(struct smccc_request *request, struct qsee_reply *reply)
{
	memset(reply, 0, sizeof *reply);
	if (app_waiting)
		return -EBUSY;
	int ret = smccc_call(request);
	*reply = (struct qsee_reply){ .result = request->results[0],
				      .type = request->results[1],
				      .data = request->results[2] };
	if (!ret && (reply->result == RESULT_INCOMPLETE || reply->result == RESULT_BLOCKED))
		app_waiting = true;
	return ret;
}

int qsee_find_app(char *name_buf, const char *name, uint32_t *app_id)
{
	size_t name_len = strlen(name);
	*app_id = 0;
	if (name_len >= QSEE_NAME_MAX)
		return -EINVAL;
	memset(name_buf, 0, QSEE_NAME_MAX);
	memcpy(name_buf, name, name_len);
	dcache_clean_invalidate_range(name_buf, QSEE_NAME_MAX);
	struct smccc_request request = {
		.function = APP_LOOKUP,
		.arg_count = 2,
		.args = { { dma_addr(name_buf), SMCCC_RW }, { (uint32_t)name_len, SMCCC_VAL } },
	};
	struct qsee_reply reply;
	int ret = call(&request, &reply);
	if (ret || reply.result == RESULT_FAILURE)
		return ret;
	if (reply.type != TYPE_APP_ID)
		return -EIO;
	*app_id = reply.data;
	return 0;
}

int qsee_start_app(const uint8_t *joined, const struct qsee_image *image, uint32_t *app_id)
{
	*app_id = 0;
	dcache_clean_invalidate_range(joined, image->image_len);
	struct smccc_request request = {
		.function = APP_START,
		.arg_count = 3,
		.args = { { image->mdt_len, SMCCC_VAL },
			  { image->image_len, SMCCC_VAL },
			  { dma_addr(joined), SMCCC_VAL } },
	};
	struct qsee_reply reply;
	int ret = call(&request, &reply);
	if (ret)
		return ret;
	if (reply.result != RESULT_SUCCESS)
		return -EIO;
	*app_id = reply.data;
	return 0;
}

int qsee_send(uint32_t app_id, const struct qsee_message *message)
{
	dcache_clean_invalidate_range(message->request, message->request_len);
	dcache_clean_invalidate_range(message->response, message->response_len);
	struct smccc_request request = {
		.function = APP_SEND,
		.arg_count = 5,
		.args = { { app_id, SMCCC_VAL },
			  { dma_addr(message->request), SMCCC_RW },
			  { message->request_len, SMCCC_VAL },
			  { dma_addr(message->response), SMCCC_RW },
			  { message->response_len, SMCCC_VAL } },
	};
	struct qsee_reply reply;
	int ret = call(&request, &reply);
	/* The app may have answered through a cached mapping of its own. */
	dcache_clean_invalidate_range(message->response, message->response_len);
	return ret ? ret : reply.result == RESULT_SUCCESS ? 0 : -EIO;
}
