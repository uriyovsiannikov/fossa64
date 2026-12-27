// SPDX-License-Identifier: BSD-2-Clause
#ifndef I915_SCANOUT_H
#define I915_SCANOUT_H

#include "kernel/shm.h"
#include "abi/framebuffer.h"

/* A private, zero-initialized object. No process may obtain a mapping
 * or a handle to these pages. Only the display owner changes its state. */
struct i915_buffer {
	struct shm_object *object;
	size_t pinned;
	uint32_t pitch, height;
	bool bound;
};

/* Each window includes a leading and trailing guard PTE. */
struct i915_binding {
	volatile uint64_t *entries;
	size_t count;
	size_t installed;
};
bool i915_bind_pair(struct i915_buffer pair[2], struct i915_binding windows[2]);
bool i915_unbind_pair(struct i915_buffer pair[2], struct i915_binding windows[2]);

const char *i915_buffer_test(uint32_t pitch, uint32_t height, struct i915_binding windows[2],
	bool live);
bool i915_buffer_create(struct i915_buffer *buffer, uint32_t pitch, uint32_t height);
bool i915_buffer_release(struct i915_buffer *buffer);
bool i915_buffer_pte(const struct i915_buffer *buffer, size_t index, uint64_t *pte);

/* Source is a retained, complete frame. Pass NULL history the first
 * time each target is filled, then alternate the two targets. */
bool i915_buffer_upload(struct i915_buffer *buffer, uint32_t width,
	const struct shm_object *source, const struct os_framebuffer_present *update,
	const struct os_framebuffer_present *previous);

#endif
