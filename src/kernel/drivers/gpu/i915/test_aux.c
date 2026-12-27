// SPDX-License-Identifier: BSD-2-Clause
#include <assert.h>
#include "aux.h"

#define BUSY (1U << 31)
#define REQUEST (1U << 19)
#define POWERED (1U << 18)
#define DONE (1U << 30)

struct mock {
	uint32_t ctl, header, reply;
	uint64_t ns;
	unsigned sends, writes, defers, size;
	bool stalled, no_power, timeout, frozen;
};

static uint32_t read_reg(void *ctx, unsigned reg)
{
	struct mock *m = ctx;
	assert(reg <= 5);
	if (!reg)
		return m->ctl;
	if (reg == 1)
		return m->reply | 0x00010203U;
	return 0x04050607U + (reg - 2) * 0x04040404U;
}

static void write_reg(void *ctx, unsigned reg, uint32_t v)
{
	struct mock *m = ctx;
	assert(reg <= 1 && !(m->ctl & BUSY));
	m->writes++;
	if (reg) {
		m->header = v;
		return;
	}
	m->ctl = v & ~(DONE | (1U << 28) | (1U << 25) | POWERED);
	if ((v & REQUEST) && !m->no_power)
		m->ctl |= POWERED;
	if (!(v & BUSY))
		return;
	assert(m->ns >= 600000 && (v & REQUEST));
	assert(((v >> 20) & 31) == 4 && (m->header >> 28) == 9);
	assert((v & 0x3ff) == ((17U << 5) | 31U));
	m->sends++;
	if (m->stalled)
		return;
	if (m->defers)
		m->reply = m->sends <= m->defers ? 0x20000000U : 0;
	m->ctl = REQUEST | POWERED | (m->timeout ? (1U << 28) : DONE) |
	    ((m->reply ? 1U : m->size) << 20);
}

static uint64_t now(void *ctx)
{
	struct mock *m = ctx;
	if (!m->frozen)
		m->ns += 50000;
	return m->ns;
}

int main(void)
{
	struct mock m = {.size = 17, .defers = 2};
	struct i915_aux_io io = {&m, read_reg, write_reg, now};
	uint8_t data[16] = {0};
	assert(i915_aux_read(&io, 0x2200, data, 16) == AUX_OK);
	assert(m.header == 0x9022000f && m.sends == 3 && !m.ctl);
	for (unsigned i = 0; i < 16; i++)
		assert(data[i] == i + 1);
	for (unsigned n = 1; n <= 16; n++) {
		m = (struct mock){.size = n + 1};
		uint8_t reply[17] = {0};
		assert(i915_aux_read(&io, 0xabcde, reply, n) == AUX_OK);
		assert(m.header == (0x9abcde00U | (n - 1)) && !reply[n]);
		for (unsigned i = 0; i < n; i++)
			assert(reply[i] == i + 1);
	}
	m = (struct mock){.ctl = REQUEST | POWERED, .size = 2};
	assert(i915_aux_read(&io, 0x100, data, 1) == AUX_OK);
	assert(m.ctl == (REQUEST | POWERED) && m.header == 0x90010000);
	m = (struct mock){.ctl = BUSY};
	assert(i915_aux_read(&io, 0, data, 16) == AUX_BUSY && !m.writes);
	assert(i915_aux_read(&io, 0xfffff, data, 2) == AUX_MALFORMED && !m.writes);
	assert(i915_aux_read(&io, 0, data, 17) == AUX_MALFORMED && !m.writes);
	m = (struct mock){.timeout = true};
	assert(i915_aux_read(&io, 0, data, 16) == AUX_TIMEOUT && m.sends == 5 && !m.ctl);
	m = (struct mock){.size = 8};
	assert(i915_aux_read(&io, 0, data, 16) == AUX_MALFORMED && !m.ctl);
	m = (struct mock){.reply = 0x10000000};
	assert(i915_aux_read(&io, 0, data, 16) == AUX_NACK && m.sends == 1 && !m.ctl);
	m = (struct mock){.no_power = true};
	assert(i915_aux_read(&io, 0, data, 16) == AUX_POWER && !m.sends && !m.ctl);
	m = (struct mock){.stalled = true};
	assert(i915_aux_read(&io, 0, data, 16) == AUX_STUCK && (m.ctl & BUSY));
	m = (struct mock){.frozen = true};
	assert(i915_aux_read(&io, 0, data, 16) == AUX_CLOCK && !m.sends && !m.ctl);
	return 0;
}
