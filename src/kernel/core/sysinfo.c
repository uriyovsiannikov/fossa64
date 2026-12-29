#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "kernel/sysinfo.h"
#include "kernel/i915.h"
#include "kernel/errno.h"
#include "kernel/module.h"
#include "kernel/pcc.h"
#include "kernel/block.h"
#include "kernel/smp.h"
#include "kernel/usb_host.h"
#include "arch/x86_64/pci.h"

static char boot_arguments[1024];
void
kernel_info_set_bootargs(const char *arguments)
{
	size_t length = 0;
	while (arguments != NULL && length < sizeof(boot_arguments) - 1 &&
	    arguments[length] != 0)
		length++;
	if (length)
		memcpy(boot_arguments, arguments, length);
	boot_arguments[length] = 0;
}
const char *
kernel_info_bootargs(void)
{
	return boot_arguments;
}

static bool
append_text(struct kernel_info_report *node, const char *text)
{
	size_t length = strlen(text);

	if (length > sizeof(node->content) - 1 - node->content_length)
		return false;
	memcpy(node->content + node->content_length, text, length);
	node->content_length += length;
	return true;
}

static bool
append_u64(struct kernel_info_report *node, uint64_t value)
{
	char digits[20];
	size_t length = 0;

	do {
		digits[length++] = (char)('0' + value % 10U);
		value /= 10U;
	} while (value != 0);
	if (length > sizeof(node->content) - 1 - node->content_length)
		return false;
	while (length != 0)
		node->content[node->content_length++] = digits[--length];
	return true;
}

static bool
append_hex(struct kernel_info_report *node, uint64_t value, unsigned int digits)
{
	static const char hex[] = "0123456789abcdef";
	if (digits > sizeof(node->content) - 1 - node->content_length)
		return false;
	for (unsigned int i = digits; i != 0; i--)
		node->content[node->content_length++] =
		    hex[(value >> ((i - 1U) * 4U)) & 15U];
	return true;
}

static bool
info_pci_identity(
    const struct pci_device_info *device, struct kernel_info_report *node)
{
	return append_hex(node, device->segment, 4) && append_text(node, ":") &&
	       append_hex(node, device->bus, 2) && append_text(node, ":") &&
	       append_hex(node, device->device, 2) && append_text(node, ".") &&
	       append_u64(node, device->function) &&
	       append_text(node, " class=") &&
	       append_hex(node, device->class_code, 2) &&
	       append_hex(node, device->subclass, 2) &&
	       append_hex(node, device->programming_interface, 2) &&
	       append_text(node, " ") &&
	       append_hex(node, device->vendor_id, 4) &&
	       append_text(node, " ") && append_hex(node, device->device_id, 4);
}

static bool
info_pci_entry(const struct pci_device_info *device, void *context)
{
	struct kernel_info_report *node = context;
	return info_pci_identity(device, node) && append_text(node, "\n");
}

static bool
append_config_id(struct kernel_info_report *node,
    const struct pci_device_info *device, uint16_t offset, unsigned int bits)
{
	uint32_t value;
	if (!pci_config_read(device->segment, device->bus, device->device,
		device->function, offset, bits, &value))
		return append_text(node, "unavailable");
	return append_hex(node, value, bits / 4U);
}

static bool
info_device_properties(const struct pci_device_info *device,
    struct kernel_info_report *node, const char *description)
{
	if (!info_pci_identity(device, node) ||
	    !append_text(node, description) ||
	    !append_text(node, "  revision=") ||
	    !append_config_id(node, device, 0x08, 8) ||
	    !append_text(node, " command=") ||
	    !append_hex(node, device->command, 4))
		return false;
	/* Subsystem fields and these interrupt offsets apply to type-0 headers.
	 */
	if ((device->header_type & 0x7fU) == 0 &&
	    (!append_text(node, " subsystem=") ||
		!append_config_id(node, device, 0x2c, 16) ||
		!append_text(node, ":") ||
		!append_config_id(node, device, 0x2e, 16) ||
		!append_text(node, " irq-line=") ||
		!append_config_id(node, device, 0x3c, 8) ||
		!append_text(node, " irq-pin=") ||
		!append_config_id(node, device, 0x3d, 8)))
		return false;
	if (!append_text(node, "\n"))
		return false;
	for (unsigned int i = 0; i < 6; i++) {
		struct pci_bar_resource bar;
		if (!pci_bar_decode(device, i, &bar) ||
		    bar.type == PCI_BAR_UNUSED)
			continue;
		const char *type = bar.type == PCI_BAR_IO ? " IO 0x"
				   : bar.type == PCI_BAR_MEMORY64
				       ? " MMIO64 0x"
				       : " MMIO32 0x";
		if (!append_text(node, "  BAR") || !append_u64(node, i) ||
		    !append_text(node, type) ||
		    !append_hex(node, bar.base,
			bar.type == PCI_BAR_MEMORY64 ? 16 : 8) ||
		    !append_text(node, "\n"))
			return false;
		i += bar.slots - 1;
	}
	return true;
}

static bool
info_netpci_entry(const struct pci_device_info *device, void *context)
{
	if (device->class_code != 0x02)
		return true;
	return info_device_properties(device, context,
	    device->subclass == 0 ? " Ethernet\n" : " Network controller\n");
}

static bool
info_audiopci_entry(const struct pci_device_info *device, void *context)
{
	struct kernel_info_report *node = context;
	if (device->class_code != 0x04)
		return true;
	const char *type =
	    device->subclass == 0x03   ? " High Definition Audio\n"
	    : device->subclass == 0x01 ? " Audio controller (AC97/legacy)\n"
	    : device->subclass == 0x00 ? " Multimedia video function\n"
				       : " Multimedia function\n";
	if (!info_device_properties(device, node, type) ||
	    !append_text(node, "  status=") ||
	    !append_config_id(node, device, 0x06, 16) ||
	    !append_text(node, " header=") ||
	    !append_hex(node, device->header_type, 2) ||
	    !append_text(node, "\n  capabilities:"))
		return false;
	uint32_t status, next;
	if (pci_config_read(device->segment, device->bus, device->device,
		device->function, 0x06, 16, &status) &&
	    (status & 0x10) && (device->header_type & 0x7fU) == 0 &&
	    pci_config_read(device->segment, device->bus, device->device,
		device->function, 0x34, 8, &next)) {
		uint64_t seen = 0;
		for (unsigned int count = 0; next != 0 && count < 48; ++count) {
			if (next < 0x40 || next > 0xfc || (next & 3) ||
			    (seen & (UINT64_C(1) << (next / 4)))) {
				if (!append_text(node, " invalid-chain"))
					return false;
				break;
			}
			seen |= UINT64_C(1) << (next / 4);
			uint32_t cap;
			if (!pci_config_read(device->segment, device->bus,
				device->device, device->function,
				(uint16_t)next, 16, &cap))
				break;
			const char *name = (cap & 0xff) == 1	  ? "PM"
					   : (cap & 0xff) == 5	  ? "MSI"
					   : (cap & 0xff) == 0x11 ? "MSI-X"
					   : (cap & 0xff) == 0x10 ? "PCIe"
								  : "id";
			if (!append_text(node, " ") ||
			    !append_text(node, name) ||
			    !append_text(node, "=") ||
			    !append_hex(node, cap & 0xff, 2) ||
			    !append_text(node, "@") ||
			    !append_hex(node, next, 2))
				return false;
			next = (cap >> 8) & 0xff;
		}
	}
	if (!append_text(node, "\n  PCI config (offset: 32-bit words):\n"))
		return false;
	for (unsigned int offset = 0; offset < 256; offset += 32) {
		if (!append_text(node, "  ") || !append_hex(node, offset, 2) ||
		    !append_text(node, ":"))
			return false;
		for (unsigned int i = 0; i < 32; i += 4)
			if (!append_text(node, " ") ||
			    !append_config_id(node, device, offset + i, 32))
				return false;
		if (!append_text(node, "\n"))
			return false;
	}
	return append_text(node, "\n");
}

static void
info_cpuid(
    uint32_t leaf, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx)
{
	__asm__ volatile("cpuid"
	    : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
	    : "a"(leaf), "c"(0)
	    : "memory");
}

static void
info_store_word(char *buffer, size_t offset, uint32_t word)
{
	for (size_t i = 0; i < 4; i++)
		buffer[offset + i] = (char)(word >> (i * 8U));
}

static int
info_audiopci(struct kernel_info_report *node)
{
	if (!append_text(node, "Audio PCI diagnostic v1 (read-only)\n") ||
	    !pci_enumerate(info_audiopci_entry, node)) {
		return -EINVAL;
	}
	if (node->content_length ==
	    strlen("Audio PCI diagnostic v1 (read-only)\n") &&
	    !append_text(node, "No PCI multimedia functions found. "
			       "For USB audio also run usbconf.\n"))
		return -EINVAL;
	return 0;
}

static int
info_pci(struct kernel_info_report *node, bool network)
{
	if (!pci_enumerate(
		network ? info_netpci_entry : info_pci_entry, node)) {
		return -EINVAL;
	}
	return 0;
}

static int
info_usb(struct kernel_info_report *node)
{
	struct usb_host_device_info devices[USB_HOST_DEVICE_MAX];
	if (!append_text(node, "controllers: ") ||
	    !append_u64(node, usb_host_controller_count()) ||
	    !append_text(node, "\nactive: ") ||
	    !append_u64(node, usb_host_available()) || !append_text(node, "\n"))
		goto overflow;
	size_t count = usb_host_device_snapshot(devices, USB_HOST_DEVICE_MAX);
	for (size_t i = 0; i < count; i++)
		if (!append_text(node, devices[i].type) ||
		    !append_text(node, " ") ||
		    !append_u64(node, devices[i].index) ||
		    !append_text(node, "\n"))
			goto overflow;
	return 0;
overflow:
	return -EINVAL;
}

static int
info_disks(struct kernel_info_report *node)
{
	if (!append_text(node, "NAME SECTORS SECTOR_SIZE BYTES\n")) {
		return -EINVAL;
	}
	for (size_t i = 0; i < block_device_count(); i++) {
		struct block_device *device = block_device_at(i);
		if (device == NULL || !append_text(node, device->name) ||
		    !append_text(node, " ") ||
		    !append_u64(node, device->sector_count) ||
		    !append_text(node, " ") ||
		    !append_u64(node, device->logical_sector_size) ||
		    !append_text(node, " ") ||
		    !append_u64(node,
			device->sector_count * device->logical_sector_size) ||
		    !append_text(node, "\n")) {
			return -EINVAL;
		}
	}
	return 0;
}

static int
info_cpuinfo(struct kernel_info_report *node)
{
	uint32_t max_leaf, eax, ebx, ecx, edx;
	uint32_t signature = 0;
	uint32_t base_family, family, base_model, model, stepping;
	char vendor[13] = "UnknownCPU";
	char brand[49] = "Unknown processor";
	size_t brand_start = 0;
	info_cpuid(0, &max_leaf, &ebx, &ecx, &edx);
	if (max_leaf >= 1U) {
		info_store_word(vendor, 0, ebx);
		info_store_word(vendor, 4, edx);
		info_store_word(vendor, 8, ecx);
		vendor[12] = '\0';
		info_cpuid(1, &signature, &ebx, &ecx, &edx);
	}
	info_cpuid(0x80000000U, &max_leaf, &ebx, &ecx, &edx);
	if (max_leaf >= 0x80000004U) {
		for (uint32_t i = 0; i < 3U; i++) {
			uint32_t leaf = 0x80000002U + i;
			info_cpuid(leaf, &eax, &ebx, &ecx, &edx);
			info_store_word(brand, i * 16U, eax);
			info_store_word(brand, i * 16U + 4U, ebx);
			info_store_word(brand, i * 16U + 8U, ecx);
			info_store_word(brand, i * 16U + 12U, edx);
		}
		brand[48] = '\0';
	}
	for (size_t i = strlen(brand); i != 0 && brand[i - 1U] == ' '; i--)
		brand[i - 1U] = '\0';
	while (brand[brand_start] == ' ')
		brand_start++;
	base_family = (signature >> 8) & 0x0fU;
	base_model = (signature >> 4) & 0x0fU;
	family = base_family == 0x0fU
		     ? base_family + ((signature >> 20) & 0xffU)
		     : base_family;
	model = (base_family == 0x06U || base_family == 0x0fU)
		    ? base_model | (((signature >> 16) & 0x0fU) << 4)
		    : base_model;
	stepping = signature & 0x0fU;
	if (!append_text(node, "processors discovered: ") ||
	    !append_u64(node, smp_discovered_count()) ||
	    !append_text(node, "\nprocessors online: ") ||
	    !append_u64(node, smp_online_count()) ||
	    !append_text(node, "\nprocessor: 0\nvendor_id: ") ||
	    !append_text(node, vendor) ||
	    !append_text(node, "\ncpu family: ") || !append_u64(node, family) ||
	    !append_text(node, "\nmodel: ") || !append_u64(node, model) ||
	    !append_text(node, "\nstepping: ") || !append_u64(node, stepping) ||
	    !append_text(node, "\nmodel name: ") ||
	    !append_text(node, brand + brand_start) ||
	    !append_text(node, "\n")) {
		return -EINVAL;
	}
	return 0;
}

static int
info_pcc(struct kernel_info_report *node)
{
	struct pcc_stats s = pcc_snapshot();
	if (!append_text(node, s.instructions ? "pcc rx=verified" : "pcc rx=off") ||
	    !append_text(node, " instructions=") || !append_u64(node, s.instructions) ||
	    !append_text(node, " max_steps=") || !append_u64(node, s.max_steps) ||
	    !append_text(node, " accepted=") || !append_u64(node, s.accepted) ||
	    !append_text(node, " dropped=") || !append_u64(node, s.dropped) ||
	    (s.instructions && !append_text(node, s.native ? " engine=x86_64" : " engine=vm")) ||
	    (s.instructions && !append_text(node, s.ipv4_arp ?
	    " contract=ipv4-arp" : " contract=basic")) ||
	    !append_text(node, " additional=") || !append_u64(node, s.additional) ||
	    !append_text(node, kernel_module_sealed() ? " modules=sealed" : " modules=normal") ||
	    !append_text(node, "\n"))
		return -EINVAL;
	return 0;
}

static int
info_modules(struct kernel_info_report *node)
{
	struct kernel_module_snapshot_entry entries[KERNEL_MODULE_LIMIT];
	size_t count;
	count = kernel_module_snapshot(
	    entries, sizeof(entries) / sizeof(entries[0]));
	for (size_t i = 0; i < count; i++) {
		if (!append_text(node, entries[i].name) ||
		    !append_text(node, "\n")) {
			return -EINVAL;
		}
	}
	return 0;
}

static bool
append_uc_version(struct kernel_info_report *node, struct intel_uc_fw_ver ver)
{
	return append_u64(node, ver.major) && append_text(node, ".") &&
	    append_u64(node, ver.minor) && append_text(node, ".") && append_u64(node, ver.patch);
}

static int
info_i915(struct kernel_info_report *node)
{
	const struct i915_snapshot *s = i915_boot_snapshot();
	if (!append_text(node, "i915: ") || !append_text(node, s->status) ||
	    !append_text(node, "\n"))
		return -EINVAL;
	if (s->gt.major && (!append_text(node, "GT IP=") ||
	    !append_u64(node, s->gt.major) || !append_text(node, ".") ||
	    !append_u64(node, s->gt.release) || !append_text(node, " step=") ||
	    !append_u64(node, s->gt.step) ||
	    !append_text(node, s->gt.estimated ? " (estimated)" : "") ||
	    !append_text(node, i915_bcs_present_active() ? " BCS0 submission=display\n" :
	    " BCS0 submission=off\n")))
		return -EINVAL;
	const struct i915_guc_info *g = &s->guc;
	if (g->status && (!append_text(node, "GuC: ") || !append_text(node, g->status) ||
	    (g->fw.major && (!append_text(node, " firmware=") || !append_uc_version(node, g->fw) ||
	    !append_text(node, " API=") || !append_uc_version(node, g->api))) ||
	    (g->dma_bytes && (!append_text(node, " DMA bytes=") || !append_u64(node, g->dma_bytes) ||
	    !append_text(node, " signature bytes=") || !append_u64(node, g->signature_bytes))) ||
	    (g->staged && (!append_text(node, " ADS=BCS0 private bytes=") ||
	    !append_u64(node, g->private_bytes) || !append_text(node, " doorbells/SQIDI=") ||
	    !append_u64(node, s->gt.doorbells_per_sqidi))) ||
	    !append_text(node, "\n")))
		return -EINVAL;
	if (g->wopcm_status && (!append_text(node, "GT WOPCM: ") ||
	    !append_text(node, g->wopcm_status) ||
	    (g->wopcm_size && (!append_text(node, " base KiB=") ||
	    !append_u64(node, g->wopcm_base / 1024) || !append_text(node, " size KiB=") ||
	    !append_u64(node, g->wopcm_size / 1024))) || !append_text(node, "\n")))
		return -EINVAL;
	if (g->observed_load && (!append_text(node, "GuC hardware: ") ||
	    !append_text(node, g->observed_load) || !append_text(node, " bootrom=") ||
	    !append_u64(node, g->bootrom) || !append_text(node, " ukernel=") ||
	    !append_u64(node, g->ukernel) || !append_text(node, " auth=") ||
	    !append_u64(node, g->auth) || !append_text(node, "\n")))
		return -EINVAL;
	if (g->reset_status && (!append_text(node, "GuC reset: ") ||
	    !append_text(node, g->reset_status) || !append_text(node, "\n")))
		return -EINVAL;
	if (g->pin_status && (!append_text(node, "GuC memory: ") ||
	    !append_text(node, g->pin_status) ||
	    (g->staged && (!append_text(node, " fw_page=") || !append_u64(node, g->fw_base / 4096) ||
	    !append_text(node, " ads_page=") || !append_u64(node, g->ads_base / 4096))) ||
	    !append_text(node, "\n")))
		return -EINVAL;
	if (g->upload_status && (!append_text(node, "GuC upload: ") ||
	    !append_text(node, g->upload_status) || !append_text(node, "\n")))
		return -EINVAL;
	if (g->ct_status && (!append_text(node, "GuC CT at boot: ") ||
	    !append_text(node, g->ct_status) || !append_text(node, " acknowledged=") ||
	    !append_u64(node, g->ct_acked) || !append_text(node, " reply=") ||
	    !append_u64(node, g->ct_reply) || !append_text(node, "\n")))
		return -EINVAL;
	if (g->ct_exchange && (!append_text(node, "GuC CT exchange: ") ||
	    !append_text(node, g->ct_exchange) || !append_text(node, " response=") ||
	    !append_u64(node, g->ct_response) || !append_text(node, "\n")))
		return -EINVAL;
	if (g->ct_boot.polls && (!append_text(node, "GuC CT after log head/tail/status H2G=") ||
	    !append_u64(node, g->ct_boot.tx_head) || !append_text(node, "/") ||
	    !append_u64(node, g->ct_boot.tx_tail) || !append_text(node, "/") ||
	    !append_u64(node, g->ct_boot.tx_status) || !append_text(node, " G2H=") ||
	    !append_u64(node, g->ct_boot.rx_head) || !append_text(node, "/") ||
	    !append_u64(node, g->ct_boot.rx_tail) || !append_text(node, "/") ||
	    !append_u64(node, g->ct_boot.rx_status) || !append_text(node, " polls=") ||
	    !append_u64(node, g->ct_boot.polls) || !append_text(node, " header=0x") ||
	    !append_hex(node, g->ct_boot.header, 8) || !append_text(node, " HXG=0x") ||
	    !append_hex(node, g->ct_boot.hxg, 8) || !append_text(node, "\n")))
		return -EINVAL;
	if (g->bcs_status && (!append_text(node, "GuC BCS0 at boot: ") ||
	    !append_text(node, g->bcs_status) || !append_text(node, " LRCA=") ||
	    !append_u64(node, g->bcs_lrc) || !append_text(node, "\n")))
		return -EINVAL;
	if (g->copy_status && (!append_text(node, "BCS0 copy: ") ||
	    !append_text(node, g->copy_status) || !append_text(node, " verified batches=") ||
	    !append_u64(node, g->copies_verified) || !append_text(node, "\n")))
		return -EINVAL;
	bool enabled;
	uint64_t vblanks = i915_vblank_count(&enabled);
	if ((enabled || vblanks || s->memory.flip_gsm) &&
	    (!append_text(node, "pipe A vblank MSI: ") ||
	    !append_text(node, enabled ? "enabled" : "off") ||
	    !append_text(node, " interrupts=") || !append_u64(node, vblanks) ||
	    !append_text(node, " (") || !append_text(node, i915_vblank_status()) || !append_text(node, ")") ||
	    !append_text(node, "\n")))
		return -EINVAL;
	struct i915_flip_stats stats;
	if (i915_flip_stats(&stats) &&
	    (!append_text(node, "pipe A flips: ") ||
	    !append_text(node, stats.disabled ? "disabled" : stats.active ? "active" : "ready") ||
	    !append_text(node, " presented=") || !append_u64(node, stats.presented) ||
	    !append_text(node, " page_flips=") || !append_u64(node, stats.page_flips) ||
	    !append_text(node, " last_sequence=") || !append_u64(node, stats.last_sequence) ||
	    !append_text(node, " failures=") || !append_u64(node, stats.failures) ||
	    (stats.bcs && (!append_text(node, " BCS0 completed=") ||
	    !append_u64(node, stats.bcs_completed) ||
	    (stats.copy_error && (!append_text(node, " copy_error=") ||
	    !append_text(node, stats.copy_error))) ||
	    !append_text(node, "\npipe A intervals: one=") || !append_u64(node, stats.one_period) ||
	    !append_text(node, " two=") || !append_u64(node, stats.two_periods) ||
	    !append_text(node, " other=") || !append_u64(node, stats.other_gaps) ||
	    (stats.sampled && (!append_text(node, "\npipe A avg_us: samples=") ||
	    !append_u64(node, stats.sampled) || !append_text(node, " outside=") ||
	    !append_u64(node, stats.outside_ns / stats.sampled / 1000) ||
	    !append_text(node, " guard=") || !append_u64(node, stats.guard_ns / stats.sampled / 1000) ||
	    !append_text(node, " stage=") || !append_u64(node, stats.stage_ns / stats.sampled / 1000) ||
	    !append_text(node, " submit=") || !append_u64(node, stats.submit_ns / stats.sampled / 1000) ||
	    !append_text(node, " overlap=") || !append_u64(node, stats.overlap_ns / stats.sampled / 1000) ||
	    !append_text(node, " wait=") || !append_u64(node, stats.wait_ns / stats.sampled / 1000) ||
	    !append_text(node, " latch=") || !append_u64(node, stats.latch_ns / stats.sampled / 1000))) ||
	    (!append_text(node, "\nBCS0 contexts: opened=") ||
	    !append_u64(node, stats.registrations) || !append_text(node, " updates=") ||
	    !append_u64(node, stats.updates) || !append_text(node, " wraps=") ||
	    !append_u64(node, stats.wraps) || !append_text(node, " closed=") ||
	    !append_u64(node, stats.retirements)) ||
	    !append_text(node, "\nBCS0 staging: cpu_bytes=") ||
	    !append_u64(node, stats.upload_bytes) || !append_text(node, " direct_bytes=") ||
	    !append_u64(node, stats.direct_bytes) || !append_text(node, " seeds=") ||
	    !append_u64(node, stats.staging_seeds) ||
	    !append_text(node, " fills=") || !append_u64(node, stats.fill_rects) ||
	    !append_text(node, " fill_pixels=") || !append_u64(node, stats.fill_pixels) ||
	    !append_text(node, " direct_fills=") || !append_u64(node, stats.direct_fills) ||
	    !append_text(node, " move_pixels=") || !append_u64(node, stats.move_pixels) ||
	    (stats.cursor_status && (!append_text(node, "\npipe A cursor: ") ||
	    !append_text(node, stats.cursor_status) || !append_text(node, " moves=") ||
	    !append_u64(node, stats.cursor_moves) || !append_text(node, " images=") ||
	    !append_u64(node, stats.cursor_images) || !append_text(node, " buf=0x") ||
	    !append_hex(node, stats.cursor_buf, 8) || !append_text(node, " wm=0x") ||
	    !append_hex(node, stats.cursor_wm, 8))) ||
	    (stats.guc.polls && (!append_text(node, "\nGuC before frame: reset=0x") ||
	    !append_hex(node, stats.guc.reset, 8) || !append_text(node, " DMA=0x") ||
	    !append_hex(node, stats.guc.dma, 8) || !append_text(node, " status=0x") ||
	    !append_hex(node, stats.guc.status, 8) || !append_text(node, " polls=") ||
	    !append_u64(node, stats.guc.polls))) ||
	    (stats.guc.phase && (!append_text(node, "\nGuC G2H phase=") ||
	    !append_text(node, stats.guc.phase) || !append_text(node, " head/tail=") ||
	    !append_u64(node, stats.guc.head) || !append_text(node, "/") ||
	    !append_u64(node, stats.guc.tail) || !append_text(node, " header=0x") ||
	    !append_hex(node, stats.guc.header, 8) || !append_text(node, " HXG=0x") ||
	    !append_hex(node, stats.guc.hxg, 8) || !append_text(node, " data=0x") ||
	    !append_hex(node, stats.guc.data, 8) || !append_text(node, " notices=") ||
	    !append_u64(node, stats.guc.notices))))) ||
	    !append_text(node, "\n")))
		return -EINVAL;
	if (s->vbt.version) {
		if (!append_text(node, "VBT BDB=") || !append_u64(node, s->vbt.version) ||
		    !append_text(node, " eDP connectors=") || !append_u64(node, s->vbt.edp_count))
			return -EINVAL;
		if (s->vbt.edp_count == 1 && (!append_text(node, " DVO=0x") ||
		    !append_hex(node, s->vbt.port, 2) || !append_text(node, " AUX=0x") ||
		    !append_hex(node, s->vbt.aux, 2)))
			return -EINVAL;
		if (!append_text(node, "\n"))
			return -EINVAL;
	}
	for (unsigned i = 0; i < s->panel.count; i++) {
		const struct i915_mode *m = &s->panel.modes[i];
		if (!append_text(node, s->panel.from_module ? "module EDID " : "firmware EDID ") ||
		    !append_u64(node, m->h.active) || !append_text(node, "x") ||
		    !append_u64(node, m->v.active) || !append_text(node, " ") ||
		    !append_u64(node, m->millihz) || !append_text(node, " mHz ") ||
		    !append_u64(node, m->clock_khz) ||
		    !append_text(node, m->preferred ? " kHz preferred\n" : " kHz\n"))
			return -EINVAL;
	}
	if (s->link_status && (!append_text(node, s->link_status) ||
	    !append_text(node, "\n")))
		return -EINVAL;
	if (s->link.lanes && (!append_text(node, "link lanes=") ||
	    !append_u64(node, s->link.lanes) || !append_text(node, " active=") ||
	    !append_u64(node, s->link.h.active) || !append_text(node, "x") ||
	    !append_u64(node, s->link.v.active) || !append_text(node, " total=") ||
	    !append_u64(node, s->link.h.total) || !append_text(node, "x") ||
	    !append_u64(node, s->link.v.total) || !append_text(node, " EDID timing=") ||
	    !append_u64(node, s->link.edid_index) || !append_text(node, "\n")))
		return -EINVAL;
	if (s->link.lanes && (!append_text(node, "PSR=") ||
	    !append_u64(node, s->link.psr) || !append_text(node, " PSR2=") ||
	    !append_u64(node, s->link.psr2) || !append_text(node, " VRR=") ||
	    !append_u64(node, s->link.vrr) || !append_text(node, "\n")))
		return -EINVAL;
	if (s->aux_status && (!append_text(node, "AUX A: ") ||
	    !append_text(node, s->aux_status) || !append_text(node, "\n")))
		return -EINVAL;
	if (s->sink.revision && (!append_text(node, "DPCD rev=0x") ||
	    !append_hex(node, s->sink.revision, 2) ||
	    !append_text(node, " max_lanes=") || !append_u64(node, s->sink.max_lanes) ||
	    !append_text(node, " lane_kbps=") || !append_u64(node, s->sink.lane_kbps) ||
	    !append_text(node, "\n")))
		return -EINVAL;
	if (s->sink.status_valid && (!append_text(node, "eDP clock recovery=") ||
	    !append_text(node, s->sink.clock_recovered ? "ok" : "failed") ||
	    !append_text(node, " channel equalization=") ||
	    !append_text(node, s->sink.channel_eq ? "ok\n" : "failed\n")))
		return -EINVAL;
	if (s->sink.payload_kbps) {
		static const char *const dsc[] = {
			[I915_DSC_UNKNOWN] = "unknown", [I915_DSC_UNSUPPORTED] = "unsupported",
			[I915_DSC_OFF] = "off", [I915_DSC_ON] = "on",
		};
		if (!append_text(node, "sink DSC=") || !append_text(node, dsc[s->sink.dsc]) ||
		    !append_text(node, " link ceiling kbit/s=") ||
		    !append_u64(node, s->sink.payload_kbps) || !append_text(node, "\n"))
			return -EINVAL;
		if (s->link.bpc && s->link.clock_khz) {
			uint64_t rgb = (uint64_t)s->link.clock_khz * 3 * s->link.bpc;
			if (!append_text(node, "uncompressed RGB ") ||
			    !append_u64(node, s->link.bpc) || !append_text(node, " bpc kbit/s=") ||
			    !append_u64(node, rgb) || !append_text(node,
			    rgb > s->sink.payload_kbps ? " exceeds link ceiling\n" : "\n"))
				return -EINVAL;
		}
	}
	if (s->link.clock_khz && (!append_text(node, "programmed pixel clock=") ||
	    !append_u64(node, s->link.clock_khz) || !append_text(node, " kHz nominal refresh=") ||
	    !append_u64(node, s->link.millihz) || !append_text(node, " mHz\n")))
		return -EINVAL;
	if (s->frame_status && (!append_text(node, "pipe A: ") ||
	    !append_text(node, s->frame_status) || !append_text(node, "\n")))
		return -EINVAL;
	if (s->measured_millihz && (!append_text(node, "measured refresh=") ||
	    !append_u64(node, s->measured_millihz) || !append_text(node, " mHz\n")))
		return -EINVAL;
	if (s->width && (!append_text(node, "plane 1A ") ||
	    !append_u64(node, s->width) || !append_text(node, "x") ||
	    !append_u64(node, s->height) || !append_text(node, " pitch=") ||
	    !append_u64(node, s->pitch) || !append_text(node, "\n")))
		return -EINVAL;
	if (s->stolen_bytes && (!append_text(node, "stolen_bytes=") ||
	    !append_u64(node, s->stolen_bytes) ||
	    !append_text(node, " reserved_top_bytes=") ||
	    !append_u64(node, s->reserved_bytes) ||
	    !append_text(node, " verified_pages=") ||
	    !append_u64(node, s->verified_pages) || !append_text(node, "\n")))
		return -EINVAL;
	const struct i915_memory *m = &s->memory;
	if (m->error && (!append_text(node, "memory scan: ") ||
	    !append_text(node, m->error) || !append_text(node, "\n")))
		return -EINVAL;
	if (m->buffer_status && (!append_text(node, "scanout trial: ") ||
	    !append_text(node, m->buffer_status) || !append_text(node, "\n")))
		return -EINVAL;
	if (m->blt_status && (!append_text(node, "BCS0 trial: ") ||
	    !append_text(node, m->blt_status) || !append_text(node, "\n")))
		return -EINVAL;
	if (m->mapped_pages && (!append_text(node, "GGTT mapped_pages=") ||
	    !append_u64(node, m->mapped_pages) || !append_text(node, " largest_zero_run=") ||
	    !append_u64(node, m->largest_zero_run) || !append_text(node, " pages\n") ||
	    !append_text(node, "GGTT opaque_local_pages=") ||
	    !append_u64(node, m->opaque_local_pages) || !append_text(node, " scanout_slots=") ||
	    !append_u64(node, !!m->candidate[0] + !!m->candidate[1]) ||
	    !append_text(node, " nonzero_windows=") ||
	    !append_u64(node, m->uninitialized_windows) || !append_text(node, "\n")))
		return -EINVAL;
	if (m->mapped_pages && (!append_text(node, "GGTT profile=") ||
	    !append_u64(node, m->scanout_profile) || !append_text(node, " malformed=") ||
	    !append_u64(node, m->malformed_pages) || !append_text(node, " guarded=") ||
	    !append_u64(node, m->guarded_runs) || !append_text(node, " longest=") ||
	    !append_u64(node, m->longest_eligible) || !append_text(node, " need=") ||
	    !append_u64(node, s->verified_pages + 2) || !append_text(node, "\n")))
		return -EINVAL;
	if (m->mapped_pages && !m->opaque_local_pages &&
	    (!append_text(node, "DSM referenced_pages=") ||
	    !append_u64(node, m->unique_dsm_pages) ||
	    !append_text(node, " largest_unmapped_run=") ||
	    !append_u64(node, m->largest_unmapped_dsm_run) || !append_text(node, " pages\n")))
		return -EINVAL;
	return 0;
}

int
kernel_info_snapshot(
    enum kernel_info_kind kind, struct kernel_info_report *report)
{
	int result;
	if (report == NULL)
		return -EINVAL;
	report->content_length = 0;
	switch (kind) {
	case KERNEL_INFO_CPU:
		result = info_cpuinfo(report);
		break;
	case KERNEL_INFO_MODULES:
		result = info_modules(report);
		break;
	case KERNEL_INFO_PCC:
		result = info_pcc(report);
		break;
	case KERNEL_INFO_PCI:
		result = info_pci(report, false);
		break;
	case KERNEL_INFO_NETPCI:
		result = info_pci(report, true);
		break;
	case KERNEL_INFO_AUDIOPCI:
		result = info_audiopci(report);
		break;
	case KERNEL_INFO_I915:
		result = info_i915(report);
		break;
	case KERNEL_INFO_USB:
		result = info_usb(report);
		break;
	case KERNEL_INFO_DISKS:
		result = info_disks(report);
		break;
	default:
		return -EINVAL;
	}
	if (result == 0)
		report->content[report->content_length] = 0;
	return result;
}
