#include "board_rev.h"

unsigned board_rev(const unsigned level[BOARD_REV_STRAPS])
{
	unsigned rev = 0;
	for (unsigned i = 0; i < BOARD_REV_STRAPS; i++)
		rev |= (level[i] ? 1u : 0u) << i;
	return rev;
}
