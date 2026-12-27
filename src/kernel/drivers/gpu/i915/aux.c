// SPDX-License-Identifier: BSD-2-Clause
/* Single-owner, polled native AUX reads on Arrow Lake-P. */
#include "aux.h"

#define SEND (1U << 31)
#define DONE (1U << 30)
#define TIMEOUT (1U << 28)
#define RX_ERROR (1U << 25)
#define W1C (DONE | TIMEOUT | RX_ERROR)
#define REQUEST (1U << 19)
#define POWERED (1U << 18)
#define SIZE_MASK (31U << 20)
#define SPECIAL (31U << 11) /* AKSV, PSR, fast sync, GTC and TBT */
#define SYNC ((17U << 5) | 31U)
#define POLL_LIMIT 1000000U

static bool
delay(const struct i915_aux_io *io, uint64_t ns)
{
	uint64_t start = io->now_ns(io->ctx);
	for (unsigned i = 0; i < POLL_LIMIT; i++) {
		if (io->now_ns(io->ctx) - start >= ns)
			return true;
		__asm__ volatile ("pause");
	}
	return false;
}

static enum i915_aux_result
transfer(const struct i915_aux_io *io, uint32_t address, uint8_t *data, size_t count)
{
	void *ctx = io->ctx;
	uint32_t ctl = io->read(ctx, 0);
	if (ctl & (SEND | SPECIAL))
		return AUX_BUSY;
	if ((ctl & (REQUEST | POWERED)) != (REQUEST | POWERED))
		return AUX_POWER;

	/* Four-byte native read header, big-endian in DATA1. No sink writes. */
	io->write(ctx, 1, 0x90000000U | (address << 8) | (uint32_t)(count - 1));
	io->write(ctx, 0, SEND | W1C | (3U << 26) | (4U << 20) | REQUEST | SYNC);
	uint64_t start = io->now_ns(ctx);
	for (unsigned i = 0; ; i++) {
		ctl = io->read(ctx, 0);
		if (!(ctl & SEND))
			break;
		if (i >= POLL_LIMIT || io->now_ns(ctx) - start >= 10000000ULL)
			return AUX_STUCK;
		__asm__ volatile ("pause");
	}
	io->write(ctx, 0, ctl | W1C);
	if (ctl & TIMEOUT)
		return AUX_TIMEOUT;
	if ((ctl & RX_ERROR) || !(ctl & DONE))
		return AUX_RECEIVE;
	unsigned bytes = (ctl & SIZE_MASK) >> 20;
	if (!bytes || bytes > 20)
		return AUX_MALFORMED;
	uint32_t word = io->read(ctx, 1);
	switch (word >> 28) {
	case 1: return AUX_NACK;
	case 2: return AUX_DEFER;
	case 0: break;
	default: return AUX_MALFORMED;
	}
	if (bytes != count + 1)
		return AUX_MALFORMED;
	for (unsigned i = 1; i < bytes; i++) {
		if (!(i & 3))
			word = io->read(ctx, 1 + i / 4);
		data[i - 1] = word >> (24 - 8 * (i & 3));
	}
	return AUX_OK;
}

enum i915_aux_result
i915_aux_read(const struct i915_aux_io *io, uint32_t address,
	uint8_t *data, size_t count)
{
	if (!data || !count || count > 16 || address > 0x100000U - count)
		return AUX_MALFORMED;
	void *ctx = io->ctx;
	uint32_t saved = io->read(ctx, 0);
	if (saved & (SEND | SPECIAL | W1C))
		return AUX_BUSY;
	if (!(saved & REQUEST) && (saved & POWERED))
		return AUX_POWER;
	enum i915_aux_result result = AUX_CLOCK;
	if (!(saved & REQUEST))
		io->write(ctx, 0, saved | REQUEST);
	/* XELPDP requires a fixed settling interval even if status is set. */
	(void)io->read(ctx, 0);
	if (delay(io, 600000)) {
		for (unsigned attempt = 0; attempt < 5; attempt++) {
			result = transfer(io, address, data, count);
			if (result != AUX_TIMEOUT && result != AUX_DEFER && result != AUX_RECEIVE)
				break;
			if (!delay(io, 500000)) {
				result = AUX_CLOCK;
				break;
			}
		}
	}
	/* Never replay SEND or cut power under an in-flight transaction. */
	if (io->read(ctx, 0) & SEND)
		return AUX_STUCK;
	io->write(ctx, 0, saved);
	uint32_t restored = io->read(ctx, 0);
	if (!(saved & REQUEST) && !delay(io, 20000))
		return AUX_CLOCK;
	if ((restored ^ saved) & REQUEST)
		return AUX_RESTORE;
	return result;
}
