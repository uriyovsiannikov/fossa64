// SPDX-License-Identifier: BSD-2-Clause
#include "scanout.h"

/* Boot-time single owner. Only restore entries we installed ourselves.
 * On a conflict keep the affected object pinned until the caller can
 * establish that no translation to its pages remains. */
bool
i915_unbind_pair(struct i915_buffer pair[2], struct i915_binding windows[2])
{
	bool ok = true;
	for (unsigned i = 2; i-- > 0;) {
		struct i915_binding *w = &windows[i];
		struct i915_buffer *b = &pair[i];
		if (!b->bound)
			continue;
		if (!w->entries || w->count != b->pinned + 2 || w->installed > b->pinned) {
			ok = false;
			continue;
		}
		while (w->installed) {
			uint64_t expected;
			volatile uint64_t *entry = &w->entries[w->installed];
			if (!i915_buffer_pte(b, w->installed - 1, &expected) ||
			    *entry != expected)
				break;
			*entry = 0;
			if (*entry)
				break;
			w->installed--;
		}
		b->bound = w->installed != 0;
		if (b->bound)
			ok = false;
	}
	return ok;
}

bool
i915_bind_pair(struct i915_buffer pair[2], struct i915_binding windows[2])
{
	uintptr_t first = (uintptr_t)windows[0].entries;
	uintptr_t second = (uintptr_t)windows[1].entries;
	unsigned lower = first < second ? 0 : 1;
	uintptr_t distance = first < second ? second - first : first - second;
	if (windows[lower].count > distance / sizeof(uint64_t) ||
	    pair[0].object == pair[1].object)
		return false;
	/* Preflight both windows before touching either. */
	for (unsigned i = 0; i < 2; i++) {
		const struct i915_binding *w = &windows[i];
		const struct i915_buffer *b = &pair[i];
		if (b->bound || !b->pinned || b->pinned > 8192 || !b->object ||
		    b->pinned != b->object->page_count || w->installed || !w->entries ||
		    ((uintptr_t)w->entries & 7) || w->count != b->pinned + 2)
			return false;
		for (size_t j = 0; j < w->count; j++)
			if (w->entries[j])
				return false;
	}
	for (unsigned i = 0; i < 2; i++) {
		struct i915_binding *w = &windows[i];
		struct i915_buffer *b = &pair[i];
		b->bound = true;
		for (size_t j = 0; j < b->pinned; j++) {
			uint64_t pte;
			volatile uint64_t *entry = &w->entries[j + 1];
			if (!i915_buffer_pte(b, j, &pte) || *entry)
				goto rollback;
			*entry = pte;
			w->installed++;
			if (*entry != pte)
				goto rollback;
		}
		if (w->entries[0] || w->entries[w->count - 1])
			goto rollback;
	}
	return true;
rollback:
	(void)i915_unbind_pair(pair, windows);
	return false;
}
