// SPDX-License-Identifier: BSD-2-Clause
#ifndef I915_SCANOUT_H
#define I915_SCANOUT_H

#include "kernel/shm.h"

/* A private, zero-initialized object. No process may obtain a mapping
 * or a handle to these pages. Only the display owner changes its state. */
struct i915_buffer {
	struct shm_object *object;
	size_t pinned;
	uint32_t pitch, height;
	bool bound;
};

bool i915_buffer_create(struct i915_buffer *buffer, uint32_t pitch, uint32_t height);
bool i915_buffer_release(struct i915_buffer *buffer);
bool i915_buffer_pte(const struct i915_buffer *buffer, size_t index, uint64_t *pte);

#endif
