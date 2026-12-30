/* Calls into the SDA429W's secure world that may take long and yield to
 * interrupts, in the SMC calling convention. */
#ifndef SMCCC_H
#define SMCCC_H
#include <stdint.h>

#define SMCCC_ARGS_MAX 10

enum smccc_arg_type {
	SMCCC_VAL,
	SMCCC_RO, /* the address of a buffer the secure world reads */
	SMCCC_RW,
	SMCCC_BUFVAL,
};

struct smccc_arg {
	uint32_t value;
	enum smccc_arg_type type;
};

struct smccc_request {
	uint32_t function;
	unsigned arg_count;
	struct smccc_arg args[SMCCC_ARGS_MAX];
	/* Set by the call: r0, and then r1 to r3. */
	int status;
	uint32_t results[3];
};

/* -EIO if the secure world returns an error in status, -EBUSY if it stays
 * busy, and -ETIMEDOUT if the call never ends. That one may still use its
 * buffers, so every later call returns -EBUSY until a reboot. */
int smccc_call(struct smccc_request *request) __attribute__((warn_unused_result));
/* One SMC with r0 to r6, which come back changed. */
void smccc_smc(uint32_t regs[7]);
#endif
