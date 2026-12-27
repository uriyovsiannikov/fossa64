// SPDX-License-Identifier: BSD-2-Clause
#include "kernel/i915.h"
#include "kernel/boot.h"
#include "display.h"

static bool
checksum(const uint8_t *p, size_t length)
{
	uint8_t sum = 0;
	for (size_t i = 0; i < length; i++)
		sum += p[i];
	return sum == 0;
}

static uint32_t
le16(const uint8_t *p)
{
	return p[0] | ((uint32_t)p[1] << 8);
}

/* DisplayID 2.0 Type VII, revision 0. All dimensions are stored minus one. */
static bool
axis(const uint8_t *p, struct i915_axis *a)
{
	a->active = le16(p) + 1;
	a->total = a->active + le16(p + 2) + 1;
	a->positive = (p[5] & 0x80) != 0;
	a->sync_start = a->active + (le16(p + 4) & 0x7fff) + 1;
	a->sync_end = a->sync_start + le16(p + 6) + 1;
	return a->sync_end <= a->total && a->total <= UINT16_MAX;
}

static void
timing(const uint8_t *p, struct i915_panel *panel)
{
	struct i915_mode m = {0};
	/* Only the target panel's progressive RGB timings. */
	if ((p[3] & 0x7f) || !axis(p + 4, &m.h) || !axis(p + 12, &m.v) ||
	    panel->count == I915_MAX_MODES)
		return;
	m.preferred = (p[3] & 0x80) != 0;
	m.clock_khz = (le16(p) | ((uint32_t)p[2] << 16)) + 1;
	uint64_t pixels = (uint64_t)m.h.total * m.v.total;
	uint64_t rate = (m.clock_khz * 1000000ULL + pixels / 2) / pixels;
	if (rate < 1000 || rate > 1000000)
		return;
	m.millihz = rate;
	panel->modes[panel->count++] = m;
}

bool
i915_panel_parse(const uint8_t *edid, size_t bytes, struct i915_panel *out)
{
	static const uint8_t header[] = {0,255,255,255,255,255,255,0};
	struct i915_panel panel = {0};
	*out = panel;
	if (!edid || bytes < 256 || bytes > 512 || bytes % 128 ||
	    edid[18] != 1 || edid[126] + 1U != bytes / 128 || !checksum(edid, 128))
		return false;
	for (unsigned i = 0; i < sizeof(header); i++)
		if (edid[i] != header[i])
			return false;
	for (size_t n = 128; n < bytes; n += 128) {
		const uint8_t *b = edid + n;
		if (!checksum(b, 128))
			return false;
		if (b[0] != 0x70 || b[1] != 0x20)
			continue;
		size_t end = 5U + b[2];
		if (end > 126 || !checksum(b + 1, end))
			return false;
		for (size_t pos = 5; pos < end;) {
			/* Some panels include zero padding in the payload length. */
			if (b[pos] == 0) {
				while (pos < end && !b[pos])
					pos++;
				if (pos != end)
					return false;
				break;
			}
			if (end - pos < 3)
				return false;
			const uint8_t *block = b + pos;
			pos += 3;
			if (block[2] > end - pos)
				return false;
			if (block[0] == 0x22 && block[1] == 0) {
				if (block[2] % 20)
					return false;
				for (size_t i = 0; i < block[2]; i += 20)
					timing(b + pos + i, &panel);
			}
			pos += block[2];
		}
	}
	*out = panel;
	return panel.count != 0;
}

void
i915_panel_boot(const struct boot_info *boot, struct i915_panel *out)
{
	if (!boot || !boot->framebuffer || !boot->memmap)
		return;
	const struct limine_framebuffer *fb = boot->framebuffer;
	uint64_t address = (uintptr_t)fb->edid;
	if (!address || address < boot->hhdm_offset ||
	    fb->edid_size > 512 || address > UINT64_MAX - fb->edid_size)
		return;
	uint64_t phys = address - boot->hhdm_offset;
	for (uint64_t i = 0; i < boot->memmap->entry_count; i++) {
		const struct limine_memmap_entry *e = boot->memmap->entries[i];
		if (e->type == LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE &&
		    phys >= e->base && phys - e->base < e->length &&
		    fb->edid_size <= e->length - (phys - e->base)) {
			i915_panel_parse(fb->edid, fb->edid_size, out);
			return;
		}
	}
}
