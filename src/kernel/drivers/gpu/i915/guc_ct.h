// SPDX-License-Identifier: BSD-2-Clause
#ifndef I915_GUC_CT_H
#define I915_GUC_CT_H

#include <linux/bitfield.h>
#include "upstream/drivers/gpu/drm/i915/gt/uc/abi/guc_communication_ctb_abi.h"
#include "upstream/drivers/gpu/drm/i915/gt/uc/abi/guc_actions_abi.h.inc"

enum { I915_H2G_WORDS = 4096 / sizeof(u32) };

/* Single producer, one page as in drm-kmod ct_write. Keep one slot empty.
 * Only advance the private cursor. The owner must flush the payload before
 * publishing the tail to the shared descriptor and notifying the GuC. */
static inline bool
i915_ct_write(volatile u32 *ring, u32 head, u32 *cursor, u16 fence,
    const u32 *action, unsigned len, bool fast)
{
	if (!ring || !cursor || !action || !len || len >= GUC_CTB_MSG_MAX_LEN ||
	    !fence || head >= I915_H2G_WORDS || *cursor >= I915_H2G_WORDS ||
	    (action[0] & (GUC_HXG_MSG_0_ORIGIN | GUC_HXG_MSG_0_TYPE)))
		return false;
	u32 tail = *cursor;
	u32 free_words = (head + I915_H2G_WORDS - tail - 1) % I915_H2G_WORDS;
	if (free_words < len + GUC_CTB_HDR_LEN)
		return false;
	ring[tail] = ((u32)fence << __bf_shf(GUC_CTB_MSG_0_FENCE)) | len;
	u32 type = fast ? GUC_HXG_TYPE_FAST_REQUEST : GUC_HXG_TYPE_REQUEST;
	for (unsigned i = 0; i < len; i++) {
		tail = (tail + 1) % I915_H2G_WORDS;
		ring[tail] = action[i] | (i ? 0 : type << __bf_shf(GUC_HXG_MSG_0_TYPE));
	}
	*cursor = (tail + 1) % I915_H2G_WORDS;
	return true;
}
#endif
