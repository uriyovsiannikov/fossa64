/* Independent finite-domain oracle for the v2 certificate transfer rules. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "kernel/pcc_program.h"

static unsigned int
category(unsigned int high, unsigned int low)
{
	return (high == 8 ? 0 : 3) + (low == 0 ? 0 : low == 6 ? 1 : 2);
}

static void
test_branch(unsigned int offset, unsigned int value)
{
	struct pcc_program program;
	uint8_t code[] = {
		'P','C','C',2,
		PCC_SHORT, 0,14,0,4,3, 0,0,63,
		PCC_EQUAL, 0, 0,0,3,2,14,0,63,
		PCC_DROP,  0, 0,0,0,1, 0,0, 0,
		PCC_DROP,  0, 0,0,0,1, 0,0, 0,
		PCC_DROP,  0, 0,0,0,1, 0,0,63
	};
	uint8_t *compare = code + 4 + 9;
	uint8_t *fall = compare + 9 + 8, *taken = fall + 9;
	compare[1] = value;
	compare[2] = offset;
	for (unsigned int t = 0; t <= 65535; t++) {
		unsigned int h = t >> 8, l = t & 255;
		unsigned int bit = 1U << category(h, l);
		if (offset == 12 || offset == 13) {
			unsigned int byte = offset == 12 ? h : l;
			*(byte == value ? taken : fall) |= bit;
		} else {
			*taken |= bit;
			*fall |= bit;
		}
	}
	assert(pcc_verify(&program, code, sizeof(code)) && program.ipv4_arp);
	/* A successor may widen the set, but cannot omit any feasible type. */
	for (unsigned int branch = 0; branch < 2; branch++) {
		uint8_t *claim = branch ? taken : fall;
		uint8_t necessary = *claim;
		for (unsigned int mask = 0; mask <= 255; mask++) {
			*claim = mask;
			bool valid = mask < 64 && (mask & necessary) == necessary;
			assert(pcc_verify(&program, code, sizeof(code)) == valid);
		}
		*claim = necessary;
	}
}

int
main(void)
{
	for (unsigned int offset = 11; offset <= 13; offset++)
		for (unsigned int byte = 0; byte <= 255; byte++)
			test_branch(offset, byte);

	struct pcc_program program;
	uint8_t unsafe[] = {
		'P','C','C',2,
		PCC_SHORT, 0,14,0,2,2, 0,0,63,
		PCC_ACCEPT,0, 0,0,0,1,14,0,63,
		PCC_DROP,  0, 0,0,0,1, 0,0,63
	};
	/* No EtherType test. Even mutually consistent forged claims cannot
	 * narrow the initial set of possible frames. */
	for (unsigned int mask = 0; mask <= 255; mask++) {
		unsafe[12] = unsafe[21] = mask;
		assert(!pcc_verify(&program, unsafe, sizeof(unsafe)));
	}
	puts("PCC contract: byte comparisons, successor masks and entry claims passed");
	return 0;
}
