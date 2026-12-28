// SPDX-License-Identifier: BSD-2-Clause
/* Intel graphics OpRegion and Video BIOS Table. See README.md. */
#include <string.h>
#include "kernel/i915.h"
#include "kernel/heap.h"
#include "display.h"

#define ASLS 0xfcU
#define OPREGION_SIZE 8192U
#define MBOX_ASLE (1U << 2)
#define MBOX_ASLE_EXT (1U << 4)
#define BDB_GENERAL_DEFINITIONS 2U
#define INTERNAL_DP 0x1004U

static uint32_t
word(const uint8_t *p)
{
	return p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t
dword(const uint8_t *p)
{
	return word(p) | (word(p + 2) << 16);
}

static bool
children(const uint8_t *p, size_t size, struct i915_vbt *vbt)
{
	if (size < 5 || p[4] < 26 || (size - 5) % p[4])
		return false;
	for (size_t pos = 5; pos < size; pos += p[4]) {
		const uint8_t *child = p + pos;
		if ((word(child + 2) & INTERNAL_DP) != INTERNAL_DP)
			continue;
		if (!vbt->edp_count) {
			vbt->port = child[16];
			vbt->aux = child[25];
		}
		vbt->edp_count++;
	}
	return true;
}

static bool
parse(const uint8_t *p, size_t length, struct i915_vbt *out)
{
	if (length < 48 || memcmp(p, "$VBT", 4))
		return false;
	size_t size = word(p + 24), offset = dword(p + 28);
	if (word(p + 22) < 48 || offset < word(p + 22) ||
	    size > length || offset > size || size - offset < 22)
		return false;
	uint8_t sum = 0;
	for (size_t i = 0; i < size; i++)
		sum += p[i];
	/* Some 7d51 OpRegion images contain an OEM-modified BDB 261.
	 * Retain only the known single-panel route as an advisory hint.
	 * A bad checksum must never authorize an AUX transaction. */
	bool advisory = sum && word(p + offset + 16) == 261 &&
	    !memcmp(p, "$VBT METEORLAKE", 15);
	if (sum && !advisory)
		return false;
	const uint8_t *bdb = p + offset;
	size_t pos = word(bdb + 18), end = word(bdb + 20);
	if (memcmp(bdb, "BIOS_DATA_BLOCK", 15) || pos < 22 ||
	    pos > end || end > size - offset || word(bdb + 16) < 158)
		return false;
	struct i915_vbt result = {.version = word(bdb + 16)};
	while (end - pos >= 3) {
		uint8_t id = bdb[pos];
		size_t bytes = word(bdb + pos + 1);
		pos += 3;
		if (id == 53 && pos < end && bdb[pos] >= 3) {
			/* MIPI sequence v3 uses an extended block length. */
			if (end - pos < 5)
				return false;
			bytes = dword(bdb + pos + 1);
			if (bytes < 5)
				return false;
		}
		if (bytes > end - pos)
			return false;
		if (id == BDB_GENERAL_DEFINITIONS) {
			if (!children(bdb + pos, bytes, &result))
				return false;
			if (advisory) {
				if (result.edp_count != 1 || result.port != 10 || result.aux != 0x40)
					return false;
				result.checksum_bad = true;
			}
			*out = result;
			return true;
		}
		pos += bytes;
	}
	return false;
}

static bool
external(const struct boot_info *boot, const uint8_t *op, uint64_t base,
	struct i915_vbt *out)
{
	uint64_t address = dword(op + 0x3ba) | ((uint64_t)dword(op + 0x3be) << 32);
	uint32_t bytes = dword(op + 0x3c2);
	if (!address || bytes < 48 || bytes > 65536)
		return false;
	if (op[23] > 2 || op[22] >= 1) {
		if (address < OPREGION_SIZE || address > UINT64_MAX - base)
			return false;
		address += base;
	}
	if (address > UINT64_MAX - bytes ||
	    (address < base + OPREGION_SIZE && address + bytes > base))
		return false;
	uint8_t *copy = kheap_alloc(bytes);
	if (!copy)
		return false;
	bool ok = acpi_nvs_read(boot, address, copy, bytes) && parse(copy, bytes, out);
	kheap_free(copy);
	return ok;
}

void
i915_vbt_boot(const struct boot_info *boot, struct i915_vbt *out)
{
	uint32_t base;
	*out = (struct i915_vbt){0};
	if (!boot || !pci_config_read(0, 0, 2, 0, ASLS, 32, &base) ||
	    !base || (base & 4095U) || base > UINT32_MAX - (OPREGION_SIZE - 1))
		return;
	uint8_t *op = kheap_alloc(OPREGION_SIZE);
	if (!op)
		return;
	if (acpi_nvs_read(boot, base, op, OPREGION_SIZE) &&
	    !memcmp(op, "IntelGraphicsMem", 16) && dword(op + 16) == 8 &&
	    (op[23] == 2 || op[23] == 3)) {
		uint32_t boxes = dword(op + 88);
		if (!(boxes & MBOX_ASLE) || !external(boot, op, base, out)) {
			size_t end = boxes & MBOX_ASLE_EXT ? 0x1c00 : OPREGION_SIZE;
			parse(op + 0x400, end - 0x400, out);
		}
	}
	kheap_free(op);
}
