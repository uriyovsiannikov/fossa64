// SPDX-License-Identifier: BSD-2-Clause
#ifndef I915_GUC_H
#define I915_GUC_H
#include "kernel/i915.h"
#include <stddef.h>

bool i915_guc_parse(const void *, size_t, struct i915_guc_info *);
#endif
