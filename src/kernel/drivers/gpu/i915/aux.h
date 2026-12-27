// SPDX-License-Identifier: BSD-2-Clause
#ifndef I915_AUX_H
#define I915_AUX_H
#include "kernel/i915.h"

/* Register numbers relative to DPA_AUX_CH_CTL in DWORDs. */
struct i915_aux_io {
	void *ctx;
	uint32_t (*read)(void *ctx, unsigned reg);
	void (*write)(void *ctx, unsigned reg, uint32_t value);
	uint64_t (*now_ns)(void *ctx);
};

enum i915_aux_result {
	AUX_OK, AUX_BUSY, AUX_TIMEOUT, AUX_RECEIVE, AUX_DEFER, AUX_NACK,
	AUX_MALFORMED, AUX_POWER, AUX_CLOCK, AUX_STUCK, AUX_RESTORE
};

enum i915_aux_result i915_aux_read(const struct i915_aux_io *io,
	uint32_t address, uint8_t *data, size_t count);
const char *i915_dpcd_read(const struct i915_aux_io *io, unsigned lanes,
	struct i915_sink *sink);
const char *i915_aux_probe(const struct pci_device_lease *claim,
	const struct pci_bar_resource *bar, struct i915_snapshot *snapshot);
#endif
