/* As the vendor's kernel calls it: r0 has the function, r1 the number of
 * arguments and their types, r2 to r4 the first three. r5 is the fourth
 * argument if that is the last one, or else the address of a buffer with
 * the fourth and all after it. */
#include <errno.h>
#include <string.h>
#include "asteroid.h"
#include "soc/mmu.h"
#include "soc/qcom/smccc.h"

#define REGISTER_ARGS 4
#define FIRST_EXTRA   3
#define TYPES_SHIFT   4
#define TYPE_BITS     2

#define STATUS_INTERRUPTED 1
#define STATUS_BUSY        (-12)
#define CALL_WAIT_MS       10000
#define BUSY_WAIT_MS       30
#define BUSY_RETRIES       67

static uint32_t extra_args[16] __attribute__((aligned(64)));
static bool stuck;

static uint32_t calc_arginfo(const struct smccc_request *request)
{
	uint32_t arginfo = request->arg_count;
	for (unsigned i = 0; i < request->arg_count; i++)
		arginfo |= (uint32_t)request->args[i].type << (TYPES_SHIFT + TYPE_BITS * i);
	return arginfo;
}

static void fill_registers(const struct smccc_request *request, uint32_t regs[7])
{
	memset(regs, 0, 7 * sizeof regs[0]);
	regs[0] = request->function;
	regs[1] = calc_arginfo(request);
	for (unsigned i = 0; i < request->arg_count && i < REGISTER_ARGS; i++)
		regs[2 + i] = request->args[i].value;
	if (request->arg_count <= REGISTER_ARGS)
		return;
	memset(extra_args, 0, sizeof extra_args);
	for (unsigned i = FIRST_EXTRA; i < request->arg_count; i++)
		extra_args[i - FIRST_EXTRA] = request->args[i].value;
	dcache_clean_invalidate_range(extra_args, sizeof extra_args);
	regs[2 + FIRST_EXTRA] = dma_addr(extra_args);
}

/* An interrupted call goes on when it is repeated with the registers as
 * they came back, the interrupted status in r0 included. */
static bool run_to_end(uint32_t regs[7])
{
	uint32_t start_t = time_ms();
	dsb();
	smccc_smc(regs);
	while (regs[0] == STATUS_INTERRUPTED) {
		if (time_ms() - start_t > CALL_WAIT_MS)
			return false;
		wdt_feed();
		smccc_smc(regs);
	}
	return true;
}

int smccc_call(struct smccc_request *request)
{
	request->status = 0;
	memset(request->results, 0, sizeof request->results);
	if (request->arg_count > SMCCC_ARGS_MAX)
		return -EINVAL;
	if (stuck)
		return -EBUSY;
	for (unsigned retries = 0;; retries++) {
		uint32_t regs[7];
		fill_registers(request, regs);
		stuck = !run_to_end(regs);
		request->status = (int)regs[0];
		if (stuck)
			return -ETIMEDOUT;
		memcpy(request->results, &regs[1], sizeof request->results);
		if (request->status != STATUS_BUSY)
			return request->status ? -EIO : 0;
		if (retries == BUSY_RETRIES)
			return -EBUSY;
		delay_ms(BUSY_WAIT_MS);
		wdt_feed();
	}
}
