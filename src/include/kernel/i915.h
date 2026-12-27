#ifndef KERNEL_I915_H
#define KERNEL_I915_H

#include "arch/x86_64/pci.h"

bool i915_matches(const struct pci_device_info *device);
void i915_boot_probe(const struct pci_device_info *device, bool read_display);

#endif
