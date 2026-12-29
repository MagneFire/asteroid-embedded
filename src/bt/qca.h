/* The files a WCN3988 is sent at power up. A TLV file starts with a type
 * byte and a 24-bit length. */
#ifndef QCA_H
#define QCA_H
#include <stdint.h>

#define QCA_PATCH_HEADER 28

struct qca_patch {
	uint32_t size; /* of the whole file */
	uint8_t download_mode;
	uint16_t product, rom_build, version;
};

/* From the first QCA_PATCH_HEADER bytes of the file. */
int qca_patch_parse(const uint8_t header[QCA_PATCH_HEADER], struct qca_patch *patch)
	__attribute__((warn_unused_result));
/* Sets the address (most significant byte first, NULL to keep the file's),
 * the UART's rate and the sleep modes in the NVM file. */
int qca_nvm_set_params(uint8_t *nvm, uint32_t size, const uint8_t *bdaddr)
	__attribute__((warn_unused_result));
#endif
