// SPDX-License-Identifier: BSD-2-Clause
#ifndef I915_GUC_H
#define I915_GUC_H
#include "kernel/i915.h"
#include <stddef.h>

struct pci_bar_resource;
void i915_wopcm_probe(const struct pci_device_lease *, const struct pci_bar_resource *,
    struct i915_snapshot *);
void i915_guc_trial(const struct boot_info *, struct i915_snapshot *);
bool i915_guc_parse(const void *, size_t, struct i915_guc_info *);
#endif
