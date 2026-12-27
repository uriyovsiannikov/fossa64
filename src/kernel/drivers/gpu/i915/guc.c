// SPDX-License-Identifier: BSD-2-Clause
/* MTL GuC 70.x CSS container. Authentication belongs to the GuC boot ROM. */
#include <string.h>
#include <linux/bitfield.h>
#include "guc.h"
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_uc_fw_abi.h"
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_uc_fw.c.inc"

bool
i915_guc_parse(const void *data, size_t bytes, struct i915_guc_info *out)
{
	struct uc_css_header css;
	*out = (struct i915_guc_info){.status = "invalid CSS layout"};
	if (!data || bytes < sizeof(css) || bytes > (2U << 20))
		return false;
	memcpy(&css, data, sizeof(css));
	/* Fixed MTL signature format. Check counts before subtracting and
	 * widen the total before multiplication, including on malformed input. */
	if (css.module_type != 6 || css.module_vendor != 0x8086 ||
	    css.header_version != 0x10000 || css.key_size_dw != 96 ||
	    css.modulus_size_dw != 96 || css.exponent_size_dw != 1 ||
	    css.header_size_dw != sizeof(css) / 4 + 96 + 96 + 1 ||
	    css.size_dw <= css.header_size_dw)
		return false;
	uint64_t total = (uint64_t)css.size_dw * 4;
	uint64_t required = total - (css.modulus_size_dw + css.exponent_size_dw) * 4;
	if (bytes != required && bytes != total)
		return false;
	uc_unpack_css_version(&out->fw, css.sw_version);
	uc_unpack_css_version(&out->api, css.vf_version);
	/* This port only stages the MTL baseline from drm-kmod or newer
	 * minor releases in the same firmware and submission ABI families. */
	if (out->fw.major != 70 || out->fw.minor < 12 ||
	    (out->fw.minor == 12 && !out->fw.patch) || out->api.major != 1) {
		out->status = "unsupported firmware or submission ABI";
		return false;
	}
	out->signature_bytes = css.key_size_dw * 4;
	out->dma_bytes = required - out->signature_bytes;
	out->private_bytes = css.private_data_size;
	out->status = "CSS parsed";
	return true;
}
