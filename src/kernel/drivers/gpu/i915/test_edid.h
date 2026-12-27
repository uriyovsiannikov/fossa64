// SPDX-License-Identifier: BSD-2-Clause
#ifndef I915_TEST_EDID_H
#define I915_TEST_EDID_H

#include <stdint.h>
#include <string.h>

static void fix_sum(uint8_t *p, size_t last)
{
	p[last] = 0;
	for (size_t i = 0; i < last; i++)
		p[last] -= p[i];
}

/* Synthetic 3120x2080 DisplayID timings at 120 and 60 Hz. */
static void test_edid(uint8_t data[256])
{
	static const uint8_t bytes[256] = {0,255,255,255,255,255,255,0,[18]=1,[126]=1,
	    [128]=0x70,0x20,43,2,0,0x22,0,40,
	    255,190,13,128,47,12,23,1,211,0,3,0,31,8,127,0,121,0,0,0,
	    255,190,13,0,47,12,23,1,211,0,3,0,31,8,31,9,25,9,0,0};
	memcpy(data, bytes, sizeof(bytes));
	fix_sum(data, 127);
	fix_sum(data + 129, 47);
	fix_sum(data + 128, 127);
}

#endif
