#ifndef KERNEL_I915_H
#define KERNEL_I915_H

#include "arch/x86_64/pci.h"

/* Set during single-threaded boot. No MMIO or physical addresses in sysctl. */
struct i915_snapshot {
	const char *status;
	uint32_t width, height, pitch, verified_pages;
	uint64_t stolen_bytes;
};

const struct i915_snapshot *i915_boot_snapshot(void);
bool i915_matches(const struct pci_device_info *device);
void i915_boot_probe(const struct pci_device_info *device, bool read_display);

#endif
