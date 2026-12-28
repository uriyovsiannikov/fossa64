// SPDX-License-Identifier: BSD-2-Clause
#include "scanout.h"

static uint64_t
original(const struct i915_binding *w, size_t index)
{
	return w->original ? w->original[index] : 0;
}

bool
i915_window_unchanged(const struct i915_binding *w)
{
	for (size_t j = 0; j < w->count; j++) {
		uint64_t expected = original(w, j);
		if (expected == UINT64_MAX || w->entries[j] != expected)
			return false;
	}
	return true;
}

/* Leave both guards non-present for the entire binding lifetime. Only
 * undo a guard if it still contains the value we installed. */
static bool
guards(struct i915_binding *w, bool install)
{
	for (unsigned i = 0; i < 2; i++) {
		size_t j = i ? w->count - 1 : 0;
		uint64_t saved = original(w, j);
		uint64_t before = install ? saved : 0, after = install ? 0 : saved;
		if (w->entries[j] == after && !install)
			continue;
		if (w->entries[j] != before)
			return false;
		if (before != after)
			w->entries[j] = after;
		if (w->entries[j] != after)
			return false;
	}
	return true;
}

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
			*entry = original(w, w->installed);
			if (*entry != original(w, w->installed))
				break;
			w->installed--;
		}
		b->bound = w->installed != 0 || !guards(w, false);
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
		if (!i915_window_unchanged(w))
			return false;
	}
	for (unsigned i = 0; i < 2; i++) {
		struct i915_binding *w = &windows[i];
		struct i915_buffer *b = &pair[i];
		b->bound = true;
		if (!guards(w, true))
			goto rollback;
		for (size_t j = 0; j < b->pinned; j++) {
			uint64_t pte;
			volatile uint64_t *entry = &w->entries[j + 1];
			if (!i915_buffer_pte(b, j, &pte) || *entry != original(w, j + 1))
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

/* The GuC pool is a single pin lifetime split across two GPU ranges.
 * Firmware comes first in the object, followed by signature, log and ADS.
 * This rollback is only valid before the first hardware DMA submission. */
static bool
pool_layout(const struct i915_buffer *pool, const struct i915_binding w[2])
{
	if (!pool || !pool->object || pool->pinned != pool->object->page_count ||
	    pool->pinned > 8192 || !w)
		return false;
	for (unsigned i = 0; i < 2; i++)
		if (!w[i].entries || ((uintptr_t)w[i].entries & 7) ||
		    w[i].count < 3 || w[i].count > pool->pinned + 2 ||
		    w[i].installed > w[i].count - 2)
			return false;
	uintptr_t a = (uintptr_t)w[0].entries, b = (uintptr_t)w[1].entries;
	return w[0].count + w[1].count == pool->pinned + 4 &&
	    (a < b ? b - a >= w[0].count * 8 : a - b >= w[1].count * 8);
}

bool
i915_guc_unbind(struct i915_buffer *pool, struct i915_binding w[2])
{
	if (!pool_layout(pool, w) || !pool->bound)
		return false;
	for (unsigned i = 2; i-- > 0;) {
		size_t start = i ? w[0].count - 2 : 0;
		while (w[i].installed) {
			uint64_t expected;
			volatile uint64_t *entry = &w[i].entries[w[i].installed];
			if (!i915_buffer_pte(pool, start + w[i].installed - 1, &expected) ||
			    *entry != expected)
				break;
			*entry = original(&w[i], w[i].installed);
			if (*entry != original(&w[i], w[i].installed))
				break;
			w[i].installed--;
		}
	}
	pool->bound = w[0].installed || w[1].installed ||
	    !guards(&w[0], false) || !guards(&w[1], false);
	return !pool->bound;
}

bool
i915_guc_bind(struct i915_buffer *pool, struct i915_binding w[2])
{
	if (!pool_layout(pool, w) || pool->bound || w[0].installed || w[1].installed)
		return false;
	for (unsigned i = 0; i < 2; i++)
		if (!i915_window_unchanged(&w[i]))
			return false;

	pool->bound = true;
	if (!guards(&w[0], true) || !guards(&w[1], true))
		goto rollback;
	size_t page = 0;
	for (unsigned i = 0; i < 2; i++) {
		for (size_t j = 1; j < w[i].count - 1; j++) {
			uint64_t pte;
			volatile uint64_t *entry = &w[i].entries[j];
			if (!i915_buffer_pte(pool, page++, &pte) || *entry != original(&w[i], j))
				goto rollback;
			*entry = pte;
			w[i].installed++;
			if (*entry != pte)
				goto rollback;
		}
	}
	for (unsigned i = 0; i < 2; i++)
		if (w[i].entries[0] || w[i].entries[w[i].count - 1])
			goto rollback;
	return true;
rollback:
	(void)i915_guc_unbind(pool, w);
	return false;
}
