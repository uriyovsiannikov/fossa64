// SPDX-License-Identifier: BSD-2-Clause
/* Single-owner, polled native AUX reads on Arrow Lake-P. */
#include "aux.h"

#include <drm/display/drm_dp.h>
#include "display/intel_dp_aux_regs.h"
#include "display/intel_dp_aux.c.inc"

#define SEND DP_AUX_CH_CTL_SEND_BUSY
#define DONE DP_AUX_CH_CTL_DONE
#define TIMEOUT DP_AUX_CH_CTL_TIME_OUT_ERROR
#define RX_ERROR DP_AUX_CH_CTL_RECEIVE_ERROR
#define W1C (DONE | TIMEOUT | RX_ERROR)
#define REQUEST XELPDP_DP_AUX_CH_CTL_POWER_REQUEST
#define POWERED XELPDP_DP_AUX_CH_CTL_POWER_STATUS
#define SPECIAL (DP_AUX_CH_CTL_AUX_AKSV_SELECT | DP_AUX_CH_CTL_PSR_DATA_AUX_REG_SKL | \
    DP_AUX_CH_CTL_FS_DATA_AUX_REG_SKL | DP_AUX_CH_CTL_GTC_DATA_AUX_REG_SKL | DP_AUX_CH_CTL_TBT_IO)
#define SYNC (DP_AUX_CH_CTL_FW_SYNC_PULSE_SKL(18) | \
    DP_AUX_CH_CTL_SYNC_PULSE_SKL(intel_dp_aux_sync_len()))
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
	uint8_t header[] = {(DP_AUX_NATIVE_READ << 4) | (address >> 16),
	    address >> 8, address, count - 1};
	io->write(ctx, 1, intel_dp_aux_pack(header, sizeof(header)));
	io->write(ctx, 0, SEND | W1C | DP_AUX_CH_CTL_TIME_OUT_MAX |
	    DP_AUX_CH_CTL_MESSAGE_SIZE(sizeof(header)) | REQUEST | SYNC);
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
	unsigned bytes = REG_FIELD_GET(DP_AUX_CH_CTL_MESSAGE_SIZE_MASK, ctl);
	if (!bytes || bytes > 20)
		return AUX_MALFORMED;
	uint32_t word = io->read(ctx, 1);
	switch (word >> 28) {
	case DP_AUX_NATIVE_REPLY_NACK: return AUX_NACK;
	case DP_AUX_NATIVE_REPLY_DEFER: return AUX_DEFER;
	case DP_AUX_NATIVE_REPLY_ACK: break;
	default: return AUX_MALFORMED;
	}
	if (bytes != count + 1)
		return AUX_MALFORMED;
	uint8_t reply[17];
	intel_dp_aux_unpack(word, reply, bytes);
	for (unsigned i = 4; i < bytes; i += 4)
		intel_dp_aux_unpack(io->read(ctx, 1 + i / 4), reply + i, bytes - i);
	for (unsigned i = 0; i < count; i++)
		data[i] = reply[i + 1];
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
