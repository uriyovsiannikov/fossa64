#include <string.h>

#include <stdint.h>
#include "limine.h"
#include "kernel/boot.h"
#include "kernel/boot_entropy.h"
#include "kernel/entropy.h"
#include "kernel/rdseed.h"
#include "kernel/virtio_rng.h"
#include "kernel/smp.h"
#include "kernel/log.h"
#include "kernel/errno.h"
#include "kernel/pmm.h"
#include "kernel/dma.h"
#include "kernel/usb_host.h"
#include "kernel/netbuf.h"
#include "kernel/netdev.h"
#include "kernel/pcc.h"
#include "kernel/network_service.h"
#include "kernel/random.h"
#include "kernel/udp_socket.h"
#include "kernel/vmm.h"
#include "kernel/heap.h"
#include "kernel/timer.h"
#include "kernel/scheduler.h"
#include "kernel/fd.h"
#include "kernel/syscall.h"
#include "kernel/elf.h"
#include "kernel/module.h"
#include "kernel/e1000_profile.h"
#include "kernel/iwl_profile.h"
#include "kernel/driver_api.h"
#include "kernel/process.h"
#include "kernel/vfs.h"
#include "kernel/devfs.h"
#include "kernel/sysinfo.h"
#include "kernel/block.h"
#include "kernel/gpt.h"
#include "kernel/root_device.h"
#include "kernel/block_silliconfs.h"
#include "kernel/silliconfs.h"
#include "kernel/tty.h"
#include "kernel/framebuffer.h"
#include "kernel/framebuffer_device.h"
#include "kernel/i915.h"
#include "kernel/nouveau.h"
#include "arch/x86_64/ahci.h"
#include "arch/x86_64/nvme.h"
#include "arch/x86_64/fpu.h"
#include "arch/x86_64/lapic.h"
#include "arch/x86_64/acpi.h"
#include "arch/x86_64/ioapic.h"
#include "arch/x86_64/pci.h"
#include "arch/x86_64/interrupts.h"
#include "arch/x86_64/ps2_keyboard.h"


#define MAIN_EEXIST 17
#define MAIN_ENOTDIR 20

static struct block_device *disk_root_device;
static struct block_silliconfs_adapter root_adapter;
static const char *boot_cmdline(void);

static void
initialize_filesystems(const struct boot_info *info)
{
	struct vnode *ramfs_root;
	struct vnode *initramfs_root;
	struct vnode *created;
	int error;

	if (!vfs_init()) {
		klog_status("VFS", false, "VFS initialization failed");
		kernel_halt();
	}
	ramfs_root = ramfs_create_root();
	if (ramfs_root == NULL || vfs_mount("/", ramfs_root) != 0) {
		klog_status("RAMFS", false, "root mount failed");
		kernel_halt();
	}
	vnode_put(ramfs_root);
	klog_status("RAMFS", true, NULL);
	error = vfs_create_path("/init", VNODE_DIRECTORY, 0755, &created);
	if (error == 0)
		vnode_put(created);
	if (error != 0 || initramfs_mount(info->initramfs->address,
	    (size_t)info->initramfs->size, &initramfs_root) != 0 ||
	    vfs_mount("/init", initramfs_root) != 0) {
		klog_status("initramfs", false, "mount failed");
		kernel_halt();
	}
	vnode_put(initramfs_root);
	klog_status("initramfs", true, NULL);
	klog("root: initramfs and ramfs mounted\n");
}

static struct vnode *
mount_disk_root(void)
{
	struct vnode *root;
	struct block_device *selected;
	int selection = root_device_select(boot_cmdline(), &selected);
	if (selection < 0) {
		klog_status("disk root", false,
		    "invalid, missing or ambiguous PARTUUID selector");
		kernel_halt();
	}
	/* Select an existing SilliconFS, without formatting any candidate. */
	for (size_t i = 0; i < block_device_count(); i++) {
		struct block_device *candidate = block_device_at(i);
		if (selection > 0 && candidate != selected)
			continue;
		if (!block_silliconfs_init(&root_adapter, candidate) ||
		    silliconfs_mount(&root_adapter.filesystem, &root) != 0)
			continue;
		disk_root_device = candidate;
		klog("disk root selected: ");
		klog(candidate->name);
		klog("\n");
		return root;
	}
	klog_status("disk root", false, "no supported disk with a valid SilliconFS found");
	kernel_halt();
}

static struct block_device live_block_device;
static struct block_silliconfs_adapter live_adapter;

static int
live_read_sectors(struct block_device *device, uint64_t sector,
	uint32_t count, void *buffer)
{
	const uint8_t *source = (const uint8_t *)device->context +
	    (size_t)sector * SILLICONFS_BLOCK_SIZE;
	for (size_t i = 0; i < (size_t)count * SILLICONFS_BLOCK_SIZE; i++)
		((uint8_t *)buffer)[i] = source[i];
	return 0;
}

static int
live_write_sectors(struct block_device *device, uint64_t sector,
	uint32_t count, const void *buffer)
{
	uint8_t *destination = (uint8_t *)device->context +
	    (size_t)sector * SILLICONFS_BLOCK_SIZE;
	for (size_t i = 0; i < (size_t)count * SILLICONFS_BLOCK_SIZE; i++)
		destination[i] = ((const uint8_t *)buffer)[i];
	return 0;
}

static int
live_flush(struct block_device *device)
{
	(void)device;
	return 0;
}

static const struct block_device_operations live_operations = {
	.read = live_read_sectors, .write = live_write_sectors, .flush = live_flush,
};

static void
mount_system_root(const struct limine_file *live_root)
{
	struct vnode *disk_root;
	struct vnode *temporary_directory;
	const struct silliconfs_device *device;
	int error;

	if (live_root != NULL) {
		uint64_t blocks = live_root->size / SILLICONFS_BLOCK_SIZE;
		if (blocks == 0 || blocks > UINT32_MAX ||
		    live_root->size % SILLICONFS_BLOCK_SIZE != 0) {
			klog_status("Live root", false, "invalid SilliconFS image size");
			kernel_halt();
		}
		/* Limine loaded the image into RAM. Writes stay in these pages. */
		live_block_device = (struct block_device){
			.name = "ram0", .logical_sector_size = SILLICONFS_BLOCK_SIZE,
			.sector_count = blocks, .operations = &live_operations,
			.context = live_root->address,
		};
		if (block_device_register(&live_block_device) != 0 ||
		    !block_silliconfs_init(&live_adapter, &live_block_device)) {
			klog_status("Live root", false, "RAM block device registration failed");
			kernel_halt();
		}
		device = &live_adapter.filesystem;
	} else {
		device = NULL;
	}
	klog(live_root != NULL ? "root: mounting live image\n" :
	    "root: mounting disk image\n");
	if (device != NULL)
		error = silliconfs_mount(device, &disk_root);
	else {
		disk_root = mount_disk_root();
		error = 0;
	}
	if (error != 0) {
		klog_status("SilliconFS", false, "root mount failed");
		klog("silliconfs error ");
		klog_u64((uint64_t)(-error));
		klog("\n");
		kernel_halt();
	}
	if (live_root != NULL)
		live_block_device.mounted = true;
	else
		disk_root_device->mounted = true;
	error = vfs_replace_root(disk_root);
	vnode_put(disk_root);
	if (error != 0) {
		klog_status("SilliconFS", false, "root switch failed");
		kernel_halt();
	}
	error = vfs_create_path("/tmp", VNODE_DIRECTORY, 01777,
	    &temporary_directory);
	if (error == -MAIN_EEXIST) {
		error = vfs_lookup("/tmp", &temporary_directory);
		if (error == 0 && temporary_directory->type != VNODE_DIRECTORY) {
			vnode_put(temporary_directory);
			error = -MAIN_ENOTDIR;
		}
	}
	if (error != 0) {
		klog_status("SilliconFS", false, "/tmp setup failed");
		klog("silliconfs /tmp error ");
		klog_u64((uint64_t)(-error));
		klog("\n");
		kernel_halt();
	}
	vnode_put(temporary_directory);
	klog_status("SilliconFS", true, NULL);
	klog(live_root != NULL ? "root: live image mounted\n" :
	    "root: disk image mounted; initramfs at /init\n");
	struct vnode *mountpoint = NULL;
	error = vfs_create_path("/dev", VNODE_DIRECTORY, 0755, &mountpoint);
	if (error == -MAIN_EEXIST) {
		error = vfs_lookup("/dev", &mountpoint);
		if (error == 0 && mountpoint->type != VNODE_DIRECTORY) {
			vnode_put(mountpoint);
			mountpoint = NULL;
			error = -MAIN_ENOTDIR;
		}
	}
	vnode_put(mountpoint);
	if (error == 0)
		error = devfs_mount("/dev");
	if (error != 0) {
		klog_status("devfs", false, "mount failed; boot continues with mountpoint unchanged");
		klog("OpenSillicon: devfs error ");
		klog_u64((uint64_t)(-error));
		klog("\n");
	} else
		klog_status("devfs", true, NULL);
}

static bool boot_has_option(const char *option);
static struct pci_device_info intel_gpu;
static uint64_t pci_device_count;
static bool qemu_e1000_present;
static bool i219_present;
static bool iwl_present;

#ifdef OPEN_SILLICON_ENABLE_QEMU_VIRTIO_RNG
static bool virtio_rng_device_found;
static bool virtio_rng_device_ambiguous;
static struct pci_device_info virtio_rng_pci_device;
#endif

static bool
record_pci_device(const struct pci_device_info *device, void *context)
{
	(void)context;
	pci_device_count++;
	if (i915_matches(device))
		intel_gpu = *device;
	if (iwl_ax201_matches(device))
		iwl_present = true;
	if (device->vendor_id == E1000_QEMU_VENDOR_ID &&
	    (device->header_type & 0x7fU) == 0 && device->class_code == 2 &&
	    device->subclass == 0 && device->programming_interface == 0) {
		if (device->device_id == E1000_I219_DEVICE_ID)
			i219_present = true;
		else if (device->device_id == E1000_QEMU_DEVICE_ID)
			qemu_e1000_present = true;
	}
	usb_host_record_controller(device);
#ifdef OPEN_SILLICON_ENABLE_QEMU_VIRTIO_RNG
	if (virtio_rng_matches_device(device)) {
		if (virtio_rng_device_found)
			virtio_rng_device_ambiguous = true;
		else {
			virtio_rng_device_found = true;
			virtio_rng_pci_device = *device;
		}
	}
#endif
	if (device->class_code == 1 && device->subclass == 8 &&
	    device->programming_interface == 2 && !boot_has_option("nvme=off"))
		nvme_discover(device);
	if (device->class_code == 0x01 && device->subclass == 0x06 &&
	    device->programming_interface == 0x01) {
		size_t disks = ahci_discover(device);
		klog("ahci disks: ");
		klog_u64(disks);
		klog("\n");
	}
	return true;
}

__attribute__((used, section(".limine_requests_start")))
static volatile uint64_t limine_requests_start[] = LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".limine_requests")))
static volatile uint64_t limine_base_revision[] = LIMINE_BASE_REVISION(5);

__attribute__((used, section(".limine_requests")))
static volatile struct limine_executable_cmdline_request cmdline_request = {
	.id = LIMINE_EXECUTABLE_CMDLINE_REQUEST_ID
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_date_at_boot_request date_request = {
	.id = LIMINE_DATE_AT_BOOT_REQUEST_ID
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_firmware_type_request firmware_request = {
	.id = LIMINE_FIRMWARE_TYPE_REQUEST_ID
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_hhdm_request hhdm_request = {
	.id = LIMINE_HHDM_REQUEST_ID
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_memmap_request memmap_request = {
	.id = LIMINE_MEMMAP_REQUEST_ID
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_framebuffer_request framebuffer_request = {
	.id = LIMINE_FRAMEBUFFER_REQUEST_ID
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_module_request module_request = {
	.id = LIMINE_MODULE_REQUEST_ID,
	.revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_rsdp_request rsdp_request = {
	.id = LIMINE_RSDP_REQUEST_ID,
	.revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_entropy_request entropy_request = {
	.id = LIMINE_ENTROPY_REQUEST_ID,
	.revision = 0,
	.value_count = BOOT_ENTROPY_MAX_VALUES
};

/* Also applies to the initial stacks Limine gives its MP processors. */
__attribute__((used, section(".limine_requests")))
static volatile struct limine_stack_size_request stack_size_request = {
	.id = LIMINE_STACK_SIZE_REQUEST_ID,
	.revision = 0,
	.stack_size = 64U * 1024U
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_tsc_frequency_request tsc_frequency_request = {
	.id = LIMINE_TSC_FREQUENCY_REQUEST_ID,
	.revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_mp_request mp_request = {
	.id = LIMINE_MP_REQUEST_ID,
	.revision = 0,
	.flags = LIMINE_MP_REQUEST_X86_64_X2APIC
};

__attribute__((used, section(".limine_requests_end")))
static volatile uint64_t limine_requests_end[] = LIMINE_REQUESTS_END_MARKER;

static void
clear_boot_entropy_values(uint64_t values[BOOT_ENTROPY_MAX_VALUES])
{
	volatile uint64_t *current = values;
	for (size_t i = 0; i < BOOT_ENTROPY_MAX_VALUES; i++)
		current[i] = 0;
}

static const char *
boot_cmdline(void)
{
	return cmdline_request.response != NULL
	    ? cmdline_request.response->cmdline
	    : NULL;
}

static bool
boot_has_option(const char *option)
{
	const char *arg = boot_cmdline();
	size_t length = strlen(option);

	while (arg != NULL && *arg != '\0') {
		while (*arg == ' ' || *arg == '\t')
			arg++;
		const char *end = arg;
		while (*end != '\0' && *end != ' ' && *end != '\t')
			end++;
		if ((size_t)(end - arg) == length && memcmp(arg, option, length) == 0)
			return true;
		arg = end;
	}
	return false;
}

static void
report_smp_bootstrap(void)
{
	if (boot_has_option("nosmp")) {
		klog("smp: disabled\n");
	} else if (stack_size_request.response == NULL) {
		klog("smp: unavailable (stack size)\n");
	} else if (timer_tsc_frequency() == 0) {
		klog("smp: unavailable (no timer frequency)\n");
	} else if (mp_request.response != NULL &&
	    mp_request.response->cpu_count > SMP_MAX_CPUS) {
		klog("smp: too many cpus: ");
		klog_u64(mp_request.response->cpu_count);
		klog(" > ");
		klog_u64(SMP_MAX_CPUS);
		klog("; using bsp\n");
	} else if (mp_request.response != NULL && smp_init(mp_request.response,
	    timer_tsc_frequency(), timer_ap_initial_count())) {
		klog("smp: bsp ready; cpus ");
		klog_u64(smp_discovered_count());
		klog(" online ");
		klog_u64(smp_online_count());
		klog("; secondary cpus ready\n");
		if (!smp_tlb_shootdown_all()) {
			klog("panic: smp tlb shootdown acknowledgement timed out\n");
			kernel_halt();
		}
		if (smp_online_count() == smp_discovered_count())
			klog_status("SMP", true, "all discovered CPUs online");
		else {
			klog("smp: partial, online ");
			klog_u64(smp_online_count());
			klog("/");
			klog_u64(smp_discovered_count());
			klog(" cpus\n");
		}
	} else {
		klog("smp: unavailable; using bsp\n");
	}
}

void
_start(void)
{
	struct boot_info info;
	struct bootstrap_allocator allocator;
	struct acpi_madt_info madt;
	struct limine_rsdp_response rsdp_response_copy;
	const struct limine_rsdp_response *rsdp_response;
	uint64_t entropy_values[BOOT_ENTROPY_MAX_VALUES];
	size_t entropy_value_count;
	enum boot_entropy_result entropy_result;
	enum boot_info_error error;
	uint64_t loaded_base_revision;
	bool revision_five_honored;
	struct dma_boot_contract validated_dma_contract;
	unsigned int boot_columns;
	unsigned int boot_rows;
	const struct limine_framebuffer_response *fb = framebuffer_request.response;

	serial_init();
	if (fb != NULL && fb->framebuffer_count != 0 && fb->framebuffers != NULL &&
	    framebuffer_text_init(fb->framebuffers[0], &boot_columns, &boot_rows))
		framebuffer_boot_splash(fb->framebuffers[0], 0, "booting kernel");
	loaded_base_revision = LIMINE_LOADED_BASE_REVISION(limine_base_revision);
	revision_five_honored =
	    LIMINE_BASE_REVISION_SUPPORTED(limine_base_revision);
	klog("limine loaded base revision ");
	klog_u64(loaded_base_revision);
	klog(revision_five_honored ? " (requested revision honored)\n" :
	    " (requested revision not honored)\n");
	if (!LIMINE_LOADED_BASE_REVISION_VALID(limine_base_revision) ||
	    loaded_base_revision < 4) {
		klog("limine base revision 4 or newer is required for boot memory and ACPI contracts\n");
		kernel_halt();
	}
	validated_dma_contract = (struct dma_boot_contract){
		.requested_revision_honored = revision_five_honored,
		.loaded_base_revision = loaded_base_revision,
		/* No LIMINE_X86_64_KEEP_IOMMU request is declared by this kernel. */
		.keep_iommu_requested = false
	};
	rsdp_response = rsdp_request.response;
	if (hhdm_request.response != NULL && rsdp_response != NULL &&
	    rsdp_response->address != NULL) {
		uint64_t rsdp_hhdm = (uintptr_t)rsdp_response->address;
		uint64_t offset = hhdm_request.response->offset;

		rsdp_response_copy = *rsdp_response;
		if (rsdp_hhdm < offset)
			rsdp_response_copy.address = NULL;
		else
			rsdp_response_copy.address =
			    (void *)(uintptr_t)(rsdp_hhdm - offset);
		rsdp_response = &rsdp_response_copy;
	}
	error = boot_info_parse(firmware_request.response, hhdm_request.response,
	    memmap_request.response, framebuffer_request.response,
	    module_request.response, rsdp_response, &info);
	if (error != BOOT_INFO_OK) {
		klog("invalid boot information, error ");
		klog_u64((uint64_t)error);
		klog("\n");
		kernel_halt();
	}
	kernel_info_set_bootargs(boot_cmdline());
	bool native_pcc = boot_has_option("pcc=native");
	bool seal_modules = boot_has_option("pcc_seal");
	bool require_ipv4_arp = boot_has_option("pcc_ipv4_arp");
	if (!native_pcc && (info.pcc_filter || boot_has_option("pcc=required") ||
	    seal_modules || require_ipv4_arp)) {
		if (!info.pcc_filter || !pcc_install(info.pcc_filter->address,
		    info.pcc_filter->size, require_ipv4_arp)) {
			klog("pcc: missing or invalid RX proof, halting\n");
			kernel_halt();
		}
		klog("pcc: verified RX filter installed\n");
	}
	if (info.i915_guc) {
		klog("boot: i915 GuC module bytes=");
		klog_u64(info.i915_guc->size);
		klog("\n");
	}
	entropy_result = boot_entropy_inspect(
	    (const struct limine_entropy_response *)(uintptr_t)
	    entropy_request.response, info.hhdm_offset, info.memmap,
	    entropy_values, &entropy_value_count);
	/* Limine explicitly classifies these values as best-effort. The bounded
	 * stack copy is handed to the provenance-preserving manager after the raw
	 * RDRAND provider has completed its own initialization. */
	if (entropy_result == BOOT_ENTROPY_AVAILABLE_UNTRUSTED ||
	    entropy_result == BOOT_ENTROPY_PARTIAL_UNTRUSTED)
		klog_status("Limine entropy response", true,
		    "best-effort values copied to bounded manager staging; untrusted");
	else if (entropy_result == BOOT_ENTROPY_MISSING ||
	    entropy_result == BOOT_ENTROPY_EMPTY)
		klog_status("Limine entropy response", false,
		    "not provided; no trusted entropy assumed");
	else
		klog_status("Limine entropy response", false,
		    "invalid response; ignored");
	(void)entropy_value_count;
	idt_init();
	if (!arch_fpu_init()) {
		klog("cpu lacks required fxsave/sse/sse2 support\n");
		kernel_halt();
	}
	if (kernel_random_init())
		klog_status("RDRAND instruction", true,
		    "available; not approved entropy for keys or TCP ISNs");
	else
		klog_status("RDRAND instruction", false,
		    "unsupported or temporarily unavailable; boot continues");
	if (kernel_rdseed_init())
		klog_status("RDSEED instruction", true,
		    "supported; bounded reads may be temporarily unavailable; no trust implied");
	else
		klog_status("RDSEED instruction", false,
		    "unsupported; boot continues without this candidate provider");
	if (kernel_entropy_init(entropy_result, entropy_values,
	    entropy_value_count)) {
		klog_status("kernel entropy manager", true,
		    "candidate sources tracked separately; cryptographic readiness disabled");
	} else {
		klog_status("kernel entropy manager", false,
		    "source inventory unavailable; boot continues fail closed");
	}
	clear_boot_entropy_values(entropy_values);
	if (!bootstrap_allocator_init(&allocator, &info)) {
		klog_status("bootstrap allocator", false, "initialization failed");
		kernel_halt();
	}
	klog_status("bootstrap allocator", true, NULL);
	if (!pmm_init(&info, &allocator)) {
		klog_status("PMM", false, "physical memory initialization failed");
		kernel_halt();
	}
	klog_status("PMM", true, NULL);
	framebuffer_boot_splash(info.framebuffer, 1, "booting vmm");
	if (!vmm_init(&info)) {
		klog_status("VMM", false, "virtual memory initialization failed");
		kernel_halt();
	}
	klog_status("VMM", true, NULL);
	if ((native_pcc || seal_modules) &&
	    !kernel_module_prepare_pcc(native_pcc, seal_modules)) {
		klog("pcc: cannot isolate native code frames, halting\n");
		kernel_halt();
	}
	/* Native text needs a fresh physical page and an RX mapping. Require
	 * the exact requested engine, even if a valid VM image is supplied. */
	if (native_pcc) {
		enum kernel_module_error result = info.pcc_filter ?
		    kernel_module_install_pcc(info.pcc_filter->address,
		    info.pcc_filter->size, require_ipv4_arp) : KERNEL_MODULE_NOT_FOUND;
		if (result != KERNEL_MODULE_OK) {
			klog("pcc: native RX module rejected: ");
			switch (result) {
			case KERNEL_MODULE_NOT_FOUND: klog("missing module"); break;
			case KERNEL_MODULE_INVALID_ELF: klog("invalid ELF layout"); break;
			case KERNEL_MODULE_INVALID_PROOF: klog("invalid proof"); break;
			case KERNEL_MODULE_CODE_MISMATCH: klog("code mismatch"); break;
			default: klog("installation failed"); break;
			}
			klog(", halting\n");
			kernel_halt();
		}
		klog("pcc: verified native RX module installed\n");
	}
	framebuffer_boot_splash(info.framebuffer, 2, "starting kernel services");
	if (!dma_init(&validated_dma_contract)) {
		klog_status("DMA subsystem", false,
		    "initialization failed");
		kernel_halt();
	}
	if (dma_identity_addressing_available()) {
		klog_status("DMA address policy", true,
		    "Limine base revision 5+, identity physical addressing; no IOMMU-preservation request");
	} else {
		klog_status("DMA address policy", false,
		    "unavailable: Limine base revision 5+ IOMMU-disabled contract not established; DMA-dependent drivers disabled");
	}
	if (!lapic_init()) {
		klog_status("LAPIC", false, "local APIC initialization failed");
		kernel_halt();
	}
	klog_status(lapic_is_x2apic() ? "x2APIC" : "xAPIC", true, NULL);
	if (!timer_init(tsc_frequency_request.response == NULL ? 0 :
	    tsc_frequency_request.response->frequency)) {
		klog_status("scheduler timer", false, "LAPIC timer initialization failed");
		kernel_halt();
	}
	klog_status("scheduler timer", true, NULL);
	if (date_request.response != NULL && date_request.response->timestamp >= 0)
		timer_set_realtime_epoch((uint64_t)date_request.response->timestamp);
	klog("smp: starting CPU discovery\n");
	report_smp_bootstrap();
	if (!kheap_init()) {
		klog_status("heap", false, "kernel heap initialization failed");
		kernel_halt();
	}
	klog_status("heap", true, NULL);
	framebuffer_boot_splash(info.framebuffer, 3, "starting console");
	if (!kernel_driver_api_export()) {
		klog_status("kernel module exports", false, "export registration failed");
		kernel_halt();
	}
	klog_status("kernel module exports", true, "driver API 2.0");
	if (!tty_init(info.framebuffer)) {
		klog_status("console", false, "terminal initialization failed");
		kernel_halt();
	}
	framebuffer_boot_splash(info.framebuffer, 3, "starting hardware");
	if (!framebuffer_device_init(info.framebuffer))
		klog("userspace framebuffer api unavailable\n");
	klog_status("console", true, NULL);
	if (!tty_framebuffer_available())
		klog("framebuffer unavailable; serial console active\n");
	if (!tty_keyboard_available())
		klog("ps/2 keyboard unavailable\n");
	if (!acpi_init(info.rsdp_physical, &madt)) {
		klog_status("ACPI", false, "initialization or MADT validation failed");
		kernel_halt();
	}
	if (!ioapic_init(&madt)) {
		klog_status("IOAPIC", false, "initialization failed");
		kernel_halt();
	}
	klog_status("ACPI and IOAPIC", true, NULL);
	if (!pci_enumerate(record_pci_device, NULL)) {
		klog_status("PCI", false, "device enumeration failed");
		kernel_halt();
	}
	klog_status("PCI", true, NULL);
	if (!boot_has_option("i915=off")) {
		bool bcs_present = boot_has_option("i915=bcs-present");
		bool bcs_damage = bcs_present || boot_has_option("i915=bcs-damage");
		bool bcs_copy = bcs_damage || boot_has_option("i915=bcs-copy");
		bool bcs_register = bcs_copy || boot_has_option("i915=bcs-register");
		bool bcs_pin = bcs_register || boot_has_option("i915=bcs-pin");
		bool ct_guc = bcs_pin || boot_has_option("i915=guc-ct");
		bool load_guc = ct_guc || boot_has_option("i915=guc-load");
		bool pin_guc = load_guc || boot_has_option("i915=guc-pin");
		bool reset_guc = pin_guc || boot_has_option("i915=guc-reset");
		bool wopcm = reset_guc || boot_has_option("i915=wopcm");
		bool conflict = wopcm && ((bcs_present && boot_has_option("i915=bcs-damage")) ||
		    (bcs_damage && boot_has_option("i915=bcs-copy")) ||
		    (bcs_copy && boot_has_option("i915=bcs-register")) ||
		    (bcs_register && boot_has_option("i915=bcs-pin")) ||
		    (bcs_pin && boot_has_option("i915=guc-ct")) ||
		    (ct_guc && boot_has_option("i915=guc-load")) ||
		    (load_guc && boot_has_option("i915=guc-pin")) ||
		    (pin_guc && boot_has_option("i915=guc-reset")) ||
		    (reset_guc && boot_has_option("i915=wopcm")) ||
		    boot_has_option("i915=flip") || boot_has_option("i915=probe") ||
		    boot_has_option("i915=memory") || boot_has_option("i915=aux") ||
		    boot_has_option("i915=bind") || (!bcs_present && boot_has_option("i915_irq=msi")));
		if (wopcm)
			klog(conflict ? "i915: conflicting modes, display probe only\n" :
			    bcs_present ? "i915: guarded BCS0 presentation selected\n" :
			    bcs_damage ? "i915: guarded BCS0 damage trial selected\n" :
			    bcs_copy ? "i915: guarded BCS0 copy trial selected\n" :
			    bcs_register ? "i915: guarded BCS0 registration trial selected\n" :
			    bcs_pin ? "i915: guarded BCS0 pin trial selected\n" :
			    ct_guc ? "i915: guarded GuC CT trial selected\n" :
			    load_guc ? "i915: guarded GuC DMA trial selected\n" :
			    pin_guc ? "i915: persistent GuC GGTT trial selected\n" :
			    reset_guc ? "i915: guarded GuC reset trial selected\n" :
			    "i915: GT forcewake and WOPCM probe selected\n");
		bool flip = !wopcm && boot_has_option("i915=flip") && !boot_has_option("i915=probe") &&
		    !boot_has_option("i915=memory") && !boot_has_option("i915=aux") &&
		    !boot_has_option("i915=bind");
		i915_boot_probe(&intel_gpu, conflict ? I915_DISPLAY : bcs_present ? I915_BCS_PRESENT :
		    bcs_damage ? I915_BCS_DAMAGE :
		    bcs_copy ? I915_BCS_COPY :
		    bcs_register ? I915_BCS_REGISTER :
		    bcs_pin ? I915_BCS_PIN :
		    ct_guc ? I915_GUC_CT :
		    load_guc ? I915_GUC_LOAD :
		    pin_guc ? I915_GUC_PIN :
		    reset_guc ? I915_GUC_RESET :
		    wopcm ? I915_WOPCM :
		    flip ? I915_FLIP : boot_has_option("i915=memory") ? I915_MEMORY :
		    boot_has_option("i915=probe") ? I915_DISPLAY :
		    boot_has_option("i915=bind") ? I915_BIND :
		    boot_has_option("i915=aux") ? I915_AUX : I915_IDENTIFY, &info);
		bool display_trial = flip || (bcs_present && !conflict && i915_boot_snapshot()->guc.retained);
		bool attached = display_trial && i915_flip_attach(&intel_gpu, &info);
		if (bcs_present && !conflict)
			klog(attached ? "i915: BCS0 ready for Weston, waiting for first frame\n" :
			    "i915: BCS0 unavailable, using CPU framebuffer\n");
		else if (display_trial)
			klog(attached ? "i915: persistent GGTT pair ready\n" :
			    "i915: flip unavailable, keeping firmware framebuffer\n");
		if (attached || (!i915_boot_snapshot()->guc.retained && i915_frame_attach(&intel_gpu)))
			klog("i915: pipe A frame counter attached\n");
	}
	if (!boot_has_option("nouveau=off"))
		nouveau_boot_probe(!boot_has_option("nouveau=nobios"),
		    !boot_has_option("nouveau=noedid"), !boot_has_option("nouveau=nodisplay"));
	gpt_discover();
	if (!usb_host_init())
		klog_status("USBX", false, "host core initialization failed");
#ifdef OPEN_SILLICON_ENABLE_QEMU_VIRTIO_RNG
	if (virtio_rng_device_ambiguous) {
		klog_status("VirtIO RNG", false,
		    "multiple supported transitional devices; provider disabled");
	} else if (virtio_rng_device_found) {
		uint32_t assigned_bar;
		enum virtio_rng_result result;
		if (!pci_virtio_rng_legacy_io_assign(&virtio_rng_pci_device,
		    0xc000U, &assigned_bar)) {
			klog_status("VirtIO RNG", false,
			    "QEMU legacy I/O BAR assignment failed; provider disabled");
			goto virtio_rng_probe_done;
		}
		virtio_rng_pci_device.bars[0] = assigned_bar;
		result = virtio_rng_init(&virtio_rng_pci_device);
		if (result != VIRTIO_RNG_OK)
			klog_status("VirtIO RNG", false,
			    "provider unavailable or bounded request failed; no entropy fallback");
	} else {
		klog_status("VirtIO RNG", false,
		    "supported transitional device absent; boot continues");
	}
virtio_rng_probe_done:
	if (!kernel_entropy_virtio_probe_complete(virtio_rng_device_found))
		klog_status("VirtIO RNG entropy status", false,
		    "manager unavailable or source already finalized");
	else if (kernel_entropy_source_state(
	    KERNEL_ENTROPY_SOURCE_VIRTIO_RNG) ==
	    KERNEL_ENTROPY_SUPPORTED) {
		uint8_t sample[VIRTIO_RNG_MAX_READ];
		struct kernel_entropy_candidate candidate;
		enum kernel_entropy_result result =
		    kernel_entropy_get_candidate(KERNEL_ENTROPY_SOURCE_VIRTIO_RNG,
		    sample, sizeof(sample), &candidate);
		for (size_t i = 0; i < sizeof(sample); i++)
			((volatile uint8_t *)sample)[i] = 0;
		if (result == KERNEL_ENTROPY_OK) {
			klog_status("VirtIO RNG", true,
			    "QEMU transitional legacy PCI I/O; manager returned host-provided candidate only");
			klog("virtio rng completion bytes ");
			klog_u64(candidate.bytes_written);
			klog("; bytes not credited as trusted entropy and not used for CSPRNG/ISN\n");
		} else {
			klog_status("VirtIO RNG", false,
			    "bounded manager read failed; provider not trusted");
		}
	}
#else
	klog_status("VirtIO RNG", false,
	    "runtime probing disabled outside the explicit QEMU profile");
#endif
	klog_status("PCI", true, "device enumeration complete");
	framebuffer_boot_splash(info.framebuffer, 4, "mounting system");
	process_system_init();
	syscall_init();
	klog_status("process subsystem", true, NULL);
	initialize_filesystems(&info);
	klog_status("VFS", true, NULL);
	mount_system_root(info.live_root);
	if (iwl_present) {
		const char *path = "/boot/modules/iwlprobe.ko";
		enum kernel_module_error result = kernel_module_load_path("iwlprobe", path);
		klog_status("iwlprobe", result == KERNEL_MODULE_OK, path);
	}
	if (i219_present || qemu_e1000_present) {
		const char *module = i219_present ? "i219" : "e1000";
		const char *path = i219_present ? "/boot/modules/i219.ko" :
		    "/boot/modules/e1000.ko";
		enum kernel_module_error result = kernel_module_load_path(module, path);
		klog_status(module, result == KERNEL_MODULE_OK, path);
		if (result != KERNEL_MODULE_OK) {
			klog(module);
			klog(" module load error ");
			klog_u64(result);
			klog("; boot continues without network\n");
		}
	}
	if (seal_modules) {
		if (!kernel_module_seal()) {
			klog("pcc: cannot seal kernel modules, halting\n");
			kernel_halt();
		}
		klog("pcc: module loading sealed before userspace\n");
	}
	if (info.live_root == NULL && block_flush(disk_root_device) != 0) {
		klog("root block flush failed\n");
		kernel_halt();
	}
	if (!scheduler_init()) {
		klog_status("scheduler", false, "initialization failed");
		kernel_halt();
	}
	klog_status("scheduler", true, NULL);
	__asm__ volatile ("sti" : : : "memory");
	if (boot_has_option("i915_irq=msi") && !boot_has_option("i915=wopcm") &&
	    !boot_has_option("i915=guc-reset") && !boot_has_option("i915=guc-pin")) {
		if (i915_vblank_attach())
			klog("i915: pipe A vblank MSI verified\n");
		else
			klog("i915: vblank MSI unavailable, retaining polling\n");
	}
	if (!scheduler_start_secondary_cpus()) {
		klog("panic: secondary cpu scheduler initialization failed\n");
		kernel_halt();
	}
	if (smp_current_cpu() != NULL && smp_online_count() > 1)
		klog("ap cooperative kernel schedulers ready\n");
	if (smp_current_cpu() != NULL) {
		if (!smp_verify_ap_idle_timers()) {
			klog("ap timer interrupt verification failed\n");
			kernel_halt();
		}
		if (!smp_verify_work_dispatch()) {
			klog("smp address-space dispatch verification failed\n");
			kernel_halt();
		}
		if (!smp_verify_ap_user_entry()) {
			klog("smp ap user entry verification failed\n");
			kernel_halt();
		}
	}
	framebuffer_boot_splash(info.framebuffer, 5, "starting init");
	klog(info.live_root != NULL ? "kernel: starting init from live image\n" :
	    "kernel: starting init from disk image\n");
	klog_flush_boot_log();
	tty_boot_splash_end();
	fd_console_framebuffer_enable(true);
	if (!tty_keyboard_available())
		usb_host_input_diagnostics();
	{
		uint64_t status = process_run_path("/sbin/init");

		if (status == UINT64_MAX)
			klog("/sbin/init missing or failed to load; halting\n");
		else {
			klog("/sbin/init exited with status ");
			klog_u64(status);
			klog("; halting\n");
		}
	}
	kernel_halt();
}
