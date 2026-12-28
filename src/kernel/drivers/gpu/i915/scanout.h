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
	const uint64_t *original;
};
bool i915_window_unchanged(const struct i915_binding *);
const uint64_t *i915_window_snapshot(unsigned first, size_t count);
bool i915_guc_bind(struct i915_buffer *, struct i915_binding [2]);
bool i915_guc_unbind(struct i915_buffer *, struct i915_binding [2]);
bool i915_buffer_flush(const struct i915_buffer *);
bool i915_bind_pair(struct i915_buffer pair[2], struct i915_binding windows[2]);
bool i915_unbind_pair(struct i915_buffer pair[2], struct i915_binding windows[2]);

struct i915_snapshot;
const char *i915_buffer_test(uint32_t pitch, uint32_t height, struct i915_binding windows[2],
	bool live, struct i915_snapshot *trial);
bool i915_buffer_create(struct i915_buffer *buffer, uint32_t pitch, uint32_t height);
bool i915_buffer_release(struct i915_buffer *buffer);
bool i915_buffer_pte(const struct i915_buffer *buffer, size_t index, uint64_t *pte);

/* Source is a retained, complete frame. Pass NULL history the first
 * time each target is filled, then alternate the two targets. */
bool i915_buffer_upload(struct i915_buffer *buffer, uint32_t width,
	const struct shm_object *source, const struct os_framebuffer_present *update,
	const struct os_framebuffer_present *previous);

/* The display owner serializes presentation and console handoff. A
 * surface remains pinned even if completion or recovery times out. */
struct i915_flip {
	/* On an uncertain DMA completion, retire both surfaces. Never retry
	 * a CPU upload into a buffer the engine may still be writing. */
	bool (*copy)(unsigned target, const struct shm_object *,
	    const struct os_framebuffer_present *, const struct os_framebuffer_present *);
	struct i915_buffer buffers[2];
	struct i915_binding windows[2];
	volatile uint32_t *pipe; /* TRANS_A_CONF through PLANE_COLOR_CTL */
	uint32_t width, boot, surface[2], control, stride, size, color;
	unsigned front, initialized; /* front == 2 denotes the firmware plane */
	bool failed, armed;
	uint32_t sequence;
	uint64_t timestamp_ns;
	uint64_t stream;
	struct os_framebuffer_present previous;
};
bool i915_flip_at_boot(const struct i915_flip *f);
bool i915_flip_prepare(struct i915_flip *f);
bool i915_flip_show(struct i915_flip *f, uint64_t stream,
	const struct shm_object *source, const struct os_framebuffer_present *update);
bool i915_flip_restore(struct i915_flip *f);

#endif
