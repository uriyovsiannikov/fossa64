#ifndef I915_DISPLAY_H
#define I915_DISPLAY_H

#include <stdbool.h>
#include <stddef.h>
#include "abi/framebuffer.h"

#define I915_PLANE_A_BASE 0x70180U
#define I915_PLANE_LENGTH 0x50U

struct i915_plane {
	uint32_t width, height, pitch;
	uint32_t surface;
	bool rgbx, flip_compatible;
};

bool i915_plane_a_active(const volatile uint32_t *regs, uint32_t surface);
bool i915_read_plane_a(const volatile uint32_t *regs, struct i915_plane *plane);
bool i915_layout_matches(const struct i915_plane *plane,
	const struct os_framebuffer_info *fb);

struct pci_device_lease;
struct pci_bar_resource;
const char *i915_check_ggtt(const struct pci_device_lease *claim,
	const struct pci_bar_resource *mmio, const struct i915_plane *plane,
	bool direct, uint64_t *offset, uint64_t *dsm_bytes, uint64_t *reserved, uint32_t *verified, uint64_t *gsm);

struct i915_snapshot;
struct i915_gt_info;
void i915_gt_probe(const struct pci_device_lease *, const struct pci_bar_resource *,
    struct i915_gt_info *);
struct boot_info;
const char *i915_live_trial(const struct pci_device_lease *claim,
	const struct pci_bar_resource *bar, const struct boot_info *boot,
	uint64_t gsm, const struct i915_snapshot *s);
const char *i915_memory_trial(const struct pci_device_lease *claim,
	const struct pci_bar_resource *bar, uint64_t gsm, struct i915_snapshot *s);
void i915_memory_scan(const struct pci_device_lease *claim,
	const struct pci_bar_resource *bar, uint64_t gsm, uint64_t offset, struct i915_snapshot *s, bool presentation);
const char *i915_frame_sample(const struct pci_device_lease *claim,
	const struct pci_bar_resource *bar, struct i915_snapshot *s);

struct i915_vbt;
void i915_vbt_boot(const struct boot_info *boot, struct i915_vbt *out);
struct i915_panel;
struct i915_link;
const char *i915_check_pipe_a(const struct pci_device_lease *claim,
	const struct pci_bar_resource *bar, const struct i915_link *link);
const char *i915_link_read(const struct pci_device_lease *claim,
	const struct pci_bar_resource *bar, const struct i915_vbt *vbt,
	const struct i915_panel *panel, bool live_only, struct i915_link *link);
bool i915_panel_parse(const uint8_t *edid, size_t bytes, struct i915_panel *out);
void i915_panel_boot(const struct boot_info *boot, struct i915_panel *out);

#endif
