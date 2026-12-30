/* The secure world's apps on the SDA429W: finding, loading and calling
 * them. All buffers must be mapped uncached. */
#ifndef QSEECOM_H
#define QSEECOM_H
#include <stdint.h>

#define QSEE_NAME_MAX   100 /* with the terminator */
#define QSEE_PIECES_MAX 18

/* How an app's ELF file is handed over: its headers and hash table (the
 * .mdt file), and then every segment once more without the gaps. */
struct qsee_image {
	uint32_t mdt_len, image_len;
	unsigned piece_count;

	struct {
		uint32_t offset, size;
	} pieces[QSEE_PIECES_MAX];
};

/* -EINVAL if it is not a signed 32-bit ELF that fits in elf_size. */
int qsee_split_image(const uint8_t *elf, uint32_t elf_size, struct qsee_image *image)
	__attribute__((warn_unused_result));
void qsee_join_image(const uint8_t *elf, const struct qsee_image *image, uint8_t *out);

/* These return the errors of smccc_call, or -EIO for a result that is not
 * success. An app that waits for a service we do not have never ends its
 * call: that is an -EIO too, and later calls return -EBUSY. */

/* *app_id is 0 if the app is not loaded. name_buf has QSEE_NAME_MAX bytes. */
int qsee_find_app(char *name_buf, const char *name, uint32_t *app_id)
	__attribute__((warn_unused_result));
int qsee_start_app(const uint8_t *joined, const struct qsee_image *image, uint32_t *app_id)
	__attribute__((warn_unused_result));

struct qsee_message {
	void *request, *response;
	uint32_t request_len, response_len;
};

int qsee_send(uint32_t app_id, const struct qsee_message *message)
	__attribute__((warn_unused_result));
#endif
