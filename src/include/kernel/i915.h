#ifndef KERNEL_I915_H
#define KERNEL_I915_H

#include "arch/x86_64/pci.h"

struct boot_info;
#define I915_MAX_MODES 8U
struct i915_axis {
	uint32_t active, sync_start, sync_end, total;
	bool positive;
};
struct i915_mode {
	struct i915_axis h, v;
	uint32_t clock_khz, millihz;
	bool preferred;
};
struct i915_panel {
	unsigned count;
	struct i915_mode modes[I915_MAX_MODES];
};

/* Set during single-threaded boot. No MMIO or physical addresses in sysctl. */
struct i915_vbt {
	uint16_t version, edp_count;
	uint8_t port, aux;
};
struct i915_link {
	struct i915_axis h, v;
	unsigned lanes, edid_index; /* one-based timing match, zero if unknown */
};
struct i915_snapshot {
	struct i915_link link;
	const char *link_status;
	struct i915_vbt vbt;
	const char *status;
	uint32_t width, height, pitch, verified_pages;
	uint64_t stolen_bytes;
	struct i915_panel panel;
};

const struct i915_snapshot *i915_boot_snapshot(void);
bool i915_matches(const struct pci_device_info *device);
void i915_boot_probe(const struct pci_device_info *device, bool read_display,
	const struct boot_info *boot);

#endif
