#ifndef KERNEL_I915_H
#define KERNEL_I915_H

#include "arch/x86_64/pci.h"

struct boot_info;
#define I915_MAX_MODES 8U
struct i915_axis {
	uint32_t active, sync_start, sync_end, total;
	bool positive;
};
struct i915_mode {
	struct i915_axis h, v;
	uint32_t clock_khz, millihz;
	bool preferred;
};
struct i915_panel {
	unsigned count;
	bool from_module;
	struct i915_mode modes[I915_MAX_MODES];
};

/* Set during single-threaded boot. No MMIO or physical addresses in sysctl. */
struct i915_vbt {
	uint16_t version, edp_count;
	uint8_t port, aux;
	bool checksum_bad;
};
struct i915_link {
	bool psr, psr2, vrr;
	uint8_t bpc;
	struct i915_axis h, v;
	uint32_t m, n, clock_khz, millihz;
	unsigned lanes, edid_index; /* one-based timing match, zero if unknown */
};
enum i915_dsc_state {
	I915_DSC_UNKNOWN, I915_DSC_UNSUPPORTED, I915_DSC_OFF, I915_DSC_ON
};
struct i915_sink {
	bool status_valid, clock_recovered, channel_eq;
	enum i915_dsc_state dsc;
	uint32_t payload_kbps;
	uint8_t revision, max_lanes;
	uint32_t lane_kbps;
};
enum i915_probe_mode { I915_IDENTIFY, I915_DISPLAY, I915_AUX, I915_MEMORY, I915_BIND, I915_FLIP, I915_WOPCM, I915_GUC_RESET, I915_GUC_PIN, I915_GUC_LOAD, I915_GUC_CT, I915_BCS_PIN, I915_BCS_REGISTER, I915_BCS_COPY, I915_BCS_DAMAGE, I915_BCS_PRESENT };
struct i915_memory {
	const char *error;
	uint32_t mapped_pages, unique_dsm_pages, opaque_local_pages;
	bool uninitialized_windows;
	uint32_t malformed_pages;
	uint32_t guarded_runs, longest_eligible;
	bool scanout_profile;
	uint32_t largest_zero_run, largest_unmapped_dsm_run;
	uint32_t cursor_guard;
	uint32_t candidate[2]; /* GGTT page indices, kernel only */
	uint64_t flip_gsm; /* kernel only, explicit flip probe */
	const char *buffer_status, *blt_status;
};
struct i915_gt_info {
	uint16_t major, doorbells_per_sqidi;
	uint8_t release, step, uc_index;
	bool estimated;
};
struct intel_uc_fw_ver { uint8_t major, minor, patch; };
struct i915_guc_info {
	const char *status;
	struct intel_uc_fw_ver fw, api;
	uint32_t dma_bytes, signature_bytes, private_bytes;
	bool staged, retained;
	uint32_t fw_base, ads_base;
	const char *pin_status, *upload_status, *ct_status;
	const char *ct_exchange, *bcs_status, *copy_status;
	uint32_t bcs_lrc, copies_verified;
	uint32_t ct_reply, ct_acked, ct_response;
	struct {
		uint32_t tx_head, tx_tail, tx_status, rx_head, rx_tail, rx_status;
		uint32_t header, hxg, polls;
	} ct_boot;
	const char *wopcm_status, *observed_load, *reset_status;
	uint32_t wopcm_base, wopcm_size;
	uint8_t bootrom, ukernel, auth;
};
struct i915_snapshot {
	struct i915_gt_info gt;
	struct i915_memory memory;
	const char *frame_status;
	uint32_t measured_millihz, refresh_millihz;
	struct i915_sink sink;
	const char *aux_status;
	struct i915_link link;
	const char *link_status;
	struct i915_vbt vbt;
	const char *status;
	uint32_t width, height, pitch, verified_pages;
	uint32_t surface; /* kernel only, never exported through hw.i915 */
	uint64_t stolen_bytes, reserved_bytes;
	struct i915_panel panel;
	struct i915_guc_info guc;
};

const struct i915_snapshot *i915_boot_snapshot(void);
struct shm_object;
struct os_framebuffer_present;
struct os_drm_compose;
int i915_compose(const struct shm_object *, const struct os_framebuffer_present *,
    const struct os_drm_compose *);
int i915_flip_present(const struct shm_object *, const struct os_framebuffer_present *);
int i915_page_flip(const struct shm_object *, uint32_t pitch, uint32_t *sequence,
    uint64_t *timestamp_ns);
struct i915_frame_probe {
	uint32_t reset, dma, status, polls;
	const char *phase;
	uint32_t head, tail, header, hxg, data, notices;
};
struct os_drm_cursor;
int i915_cursor_update(const struct shm_object *, const struct os_drm_cursor *, const uint32_t *);
struct i915_flip_stats {
	const char *cursor_status;
	uint32_t cursor_buf, cursor_wm;
	uint64_t cursor_moves, cursor_images;
	struct i915_frame_probe guc;
	uint64_t presented, page_flips, failures;
	uint64_t sampled, outside_ns, guard_ns, stage_ns, submit_ns, overlap_ns, wait_ns, latch_ns;
	uint64_t one_period, two_periods, other_gaps;
	uint32_t last_sequence;
	bool active, disabled, bcs;
	const char *copy_error;
	uint64_t move_pixels, direct_bytes, direct_fills, upload_bytes, staging_seeds, fill_rects, fill_pixels;
	bool last_fill;
	uint64_t bcs_completed, registrations, updates, wraps, retirements;
};
bool i915_flip_stats(struct i915_flip_stats *);
bool i915_flip_leave(const struct shm_object *);
void i915_vblank_watchdog(void);
bool i915_vblank_attach(void);
bool i915_vblank_sequence(uint32_t *sequence);
const char *i915_vblank_status(void);
bool i915_irq_start(const struct pci_device_lease *, const struct pci_bar_resource *);
uint64_t i915_vblank_count(bool *enabled);
bool i915_bcs_present_active(void);
bool i915_flip_attach(const struct pci_device_info *, const struct boot_info *);
bool i915_frame_attach(const struct pci_device_info *device);
bool i915_frame_counter(uint32_t *sequence);
bool i915_matches(const struct pci_device_info *device);
void i915_boot_probe(const struct pci_device_info *device, enum i915_probe_mode mode,
	const struct boot_info *boot);

#endif
