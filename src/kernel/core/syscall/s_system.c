#include "syscall_internal.h"
#include "abi/sysctl.h"
#include "abi/inet.h"
#include "kernel/cyclone_net.h"
#include "kernel/pmm.h"
#include "kernel/text.h"
#include "kernel/sysinfo.h"
#include "kernel/heap.h"
#include "kernel/witness.h"
#include "kernel/timer.h"
#include "kernel/driver_api.h"
#include "kernel/fd.h"
#include "kernel/smp.h"
#include "kernel/scheduler.h"
#include "kernel/version.h"

#include "arch/x86_64/acpi.h"
#include "arch/x86_64/reset.h"
#include "kernel/block.h"
#include "kernel/module.h"
#include "kernel/process.h"
#include "kernel/vfs.h"
#include "kernel/vmm.h"

#include <string.h>

struct sysctl_value {
	union {
		int32_t integer;
		uint64_t wide;
		struct os_ipv4_config ipv4;
		struct os_pcc_status pcc;
		struct os_witness_info witness;
		struct os_lockprof_info profile;
		uint8_t dns[4];
		struct os_malloc_type types[M_TYPE_COUNT];
		struct os_loadavg load;
		struct os_vmstat vm;
		struct os_cpu_time cpus[SMP_MAX_CPUS];
		struct os_process_info processes[OS_PROCESS_INFO_MAX];
	} number;
	void *allocated;
	const void *data;
	size_t size;
};

static int sysctl_report(enum kernel_info_kind kind, struct sysctl_value *value)
{
	struct kernel_info_report *report = kheap_alloc(sizeof(*report));
	if (report == NULL)
		return ENOMEM;
	value->allocated = report;
	int result = kernel_info_snapshot(kind, report);
	if (result != 0)
		return -result;
	value->data = report->content;
	value->size = report->content_length + 1;
	return 0;
}

static void
vm_snapshot(struct os_vmstat *out)
{
	struct pmm_page_stats pages;
	struct block_io_stats io;
	struct interrupt_stats irq;
	pmm_page_snapshot(&pages);
	block_io_snapshot(&io);
	interrupt_snapshot(&irq);
	*out = (struct os_vmstat){
		.version = OS_VMSTAT_VERSION, .page_size = PMM_PAGE_SIZE,
		.uptime_ns = timer_uptime_ns(),
		.usable_pages = pages.usable, .free_pages = pages.free,
		.allocated_total = pages.allocated_total, .freed_total = pages.freed_total,
		.reads = io.reads, .writes = io.writes,
		.read_bytes = io.read_bytes, .written_bytes = io.written_bytes,
		.faults = irq.faults, .interrupts = irq.interrupts, .syscalls = irq.syscalls
	};
	process_thread_counts(&out->runnable, &out->blocked);
	scheduler_switch_totals(&out->kernel_switches, &out->user_switches);
	size_t count = smp_discovered_count();
	for (size_t i = 0; i < (count ? count : 1); i++) {
		struct os_cpu_time t;
		timer_cpu_time(i, &t);
		out->user_ticks += t.user;
		out->system_ticks += t.system;
		out->idle_ticks += t.idle;
	}
}

static int sysctl_value(const int name[2], struct sysctl_value *value)
{
	const char *text = NULL;
	if (name[0] == CTL_KERN) {
		switch (name[1]) {
		case KERN_LOCKPROF: {
			struct os_lockprof_info *info = &value->number.profile;
			struct os_lockprof_record *rows = NULL;
			if (lockprof_enabled()) {
				size_t bytes = sizeof(*info) + 2 * WITNESS_CAPACITY * sizeof(*rows);
				info = kheap_alloc(bytes);
				if (!info)
					return ENOMEM;
				value->allocated = info;
				rows = (struct os_lockprof_record *)(info + 1);
			}
			value->size = lockprof_snapshot(info, rows);
			value->data = info;
			return 0;
		}
		case KERN_WITNESS:
		case KERN_WITNESS_LOCKS: {
			struct os_witness_info *info = &value->number.witness;
			struct os_witness_lock *rows = NULL;
			if (name[1] == KERN_WITNESS_LOCKS && witness_enabled()) {
				size_t bytes = sizeof(*info) + 2 * WITNESS_CAPACITY * sizeof(*rows);
				info = kheap_alloc(bytes);
				if (!info)
					return ENOMEM;
				value->allocated = info;
				rows = (struct os_witness_lock *)(info + 1);
			}
			value->size = witness_snapshot(info, rows);
			value->data = info;
			return 0;
		}
		case KERN_BOOTARGS:
			text = kernel_info_bootargs();
			break;
		case KERN_DRIVERAPI:
			value->number.integer = kernel_driver_api_version();
			break;
		case KERN_MODULES:
			return sysctl_report(KERNEL_INFO_MODULES, value);
		case KERN_PCC:
		case KERN_PCC_EXEC:
			if (!process_pcc_status(&value->number.pcc, name[1] == KERN_PCC_EXEC))
				return ESRCH;
			value->data = &value->number.pcc;
			value->size = sizeof(value->number.pcc);
			return 0;
		case KERN_UPTIME_NS:
			value->number.wide = timer_uptime_ns();
			value->data = &value->number.wide;
			value->size = sizeof(value->number.wide);
			return 0;
		case KERN_OSTYPE:
			text = KERNEL_OSTYPE;
			break;
		case KERN_OSRELEASE:
			text = KERNEL_OSRELEASE;
			break;
		case KERN_VERSION:
			text = KERNEL_VERSION;
			break;
		case KERN_HOSTNAME:
			text = KERNEL_HOSTNAME;
			break;
		case KERN_CP_TIMES: {
			size_t n = 0;
			for (size_t i = 0; i < smp_discovered_count(); i++) {
				struct smp_cpu *cpu = smp_cpu_at(i);
				if (__atomic_load_n(&cpu->state, __ATOMIC_ACQUIRE) == SMP_CPU_ONLINE)
					timer_cpu_time(i, &value->number.cpus[n++]);
			}
			if (!n)
				timer_cpu_time(0, &value->number.cpus[n++]);
			value->data = value->number.cpus;
			value->size = n * sizeof(value->number.cpus[0]);
			return 0;
		}
		case KERN_PROC_STATS: {
			struct os_process_stats *stats = kheap_alloc(
			    OS_PROCESS_INFO_MAX * sizeof(*stats));
			if (!stats)
				return ENOMEM;
			value->allocated = stats;
			int count = process_stats_snapshot(stats, OS_PROCESS_INFO_MAX);
			if (count < 0)
				return -count;
			value->data = stats;
			value->size = (size_t)count * sizeof(*stats);
			return 0;
		}
		case KERN_PROC_ALL: {
			int count = process_info_snapshot(
			    value->number.processes, OS_PROCESS_INFO_MAX);
			if (count < 0)
				return -count;
			value->data = value->number.processes;
			value->size =
			    (size_t)count * sizeof(value->number.processes[0]);
			return 0;
		}
		case KERN_MAXFILESPERPROC:
			value->number.integer = FD_TABLE_CAPACITY;
			break;
		default:
			return ENOENT;
		}
	} else if (name[0] == CTL_VM) {
		switch (name[1]) {
		case VM_STATS:
			vm_snapshot(&value->number.vm);
			value->data = &value->number.vm;
			value->size = sizeof(value->number.vm);
			return 0;
		case VM_LOADAVG:
			process_loadavg(&value->number.load);
			value->data = &value->number.load;
			value->size = sizeof(value->number.load);
			return 0;
		case VM_MALLOC_TYPES: {
			static const char names[][16] = {
				[M_TEMP] = "temp", [M_PIPE] = "pipe",
				[M_SOCKET] = "socket", [M_TTY] = "tty",
				[M_RAMFS] = "ramfs", [M_THREAD] = "thread"
			};
			_Static_assert(sizeof(names) / sizeof(names[0]) == M_TYPE_COUNT,
			    "missing malloc type name");
			struct kheap_stats stats;
			kheap_get_stats(&stats);
			for (unsigned i = 0; i < M_TYPE_COUNT; i++) {
				struct os_malloc_type *row = &value->number.types[i];
				memcpy(row->name, names[i], sizeof(row->name));
				row->objects = stats.usage[i].objects;
				row->bytes = stats.usage[i].bytes;
			}
			value->data = value->number.types;
			value->size = sizeof(value->number.types);
			return 0;
		}
		case VM_HEAP_PAGES:
		case VM_HEAP_OBJECTS:
		case VM_HEAP_POOLPAGES:
		case VM_HEAP_SPARES:
		case VM_HEAP_FREEBYTES:
		case VM_HEAP_LARGEST:
		{
			struct kheap_stats stats;
			kheap_get_stats(&stats);
			switch (name[1]) {
			case VM_HEAP_PAGES: value->number.wide = stats.arena_pages + stats.pool_pages; break;
			case VM_HEAP_OBJECTS: value->number.wide = stats.live_objects; break;
			case VM_HEAP_POOLPAGES: value->number.wide = stats.pool_pages; break;
			case VM_HEAP_SPARES: value->number.wide = stats.spare_pages; break;
			case VM_HEAP_FREEBYTES: value->number.wide = stats.arena_free_bytes; break;
			case VM_HEAP_LARGEST: value->number.wide = stats.largest_free_block; break;
			}
			break;
		}
		case VM_FREEPAGES:
			value->number.wide = pmm_free_pages();
			break;
		case VM_TEXTPAGES:
		case VM_TEXTREFS:
			value->number.wide = text_page_count(name[1] == VM_TEXTREFS);
			break;
		default:
			return ENOENT;
		}
		value->data = &value->number.wide;
		value->size = sizeof(value->number.wide);
		return 0;
	} else if (name[0] == CTL_NET) {
		switch (name[1]) {
		case NET_PCC:
			return sysctl_report(KERNEL_INFO_PCC, value);
		case NET_INTERFACE:
			text = cyclone_net_device_name();
			if (text == NULL)
				return ENXIO;
			break;
		case NET_IPV4_CONFIG:
			if (!cyclone_net_ipv4_config(value->number.ipv4.address,
				value->number.ipv4.netmask,
				value->number.ipv4.gateway))
				return EAGAIN;
			value->data = &value->number.ipv4;
			value->size = sizeof(value->number.ipv4);
			return 0;
		case NET_IPV4_DNS:
			if (!cyclone_net_dns_server(value->number.dns))
				return EAGAIN;
			value->data = value->number.dns;
			value->size = sizeof(value->number.dns);
			return 0;
		default:
			return ENOENT;
		}
	} else if (name[0] == CTL_HW) {
		switch (name[1]) {
		case HW_CPUINFO:
			return sysctl_report(KERNEL_INFO_CPU, value);
		case HW_PCI:
			return sysctl_report(KERNEL_INFO_PCI, value);
		case HW_USB:
			return sysctl_report(KERNEL_INFO_USB, value);
		case HW_DISKSTATS: {
			// Device registration and partition replacement are BSP-owned.
			size_t count = block_device_count(), used = 0;
			if (!count)
				return 0;
			struct os_diskstats *rows = kheap_alloc(count * sizeof(*rows));
			if (!rows)
				return ENOMEM;
			value->allocated = rows;
			for (size_t i = 0; i < count; i++)
				if (block_disk_snapshot(block_device_at(i), &rows[used]))
					used++;
			value->data = rows;
			value->size = used * sizeof(*rows);
			return 0;
		}
		case HW_DISKS:
			return sysctl_report(KERNEL_INFO_DISKS, value);
		case HW_NETPCI:
			return sysctl_report(KERNEL_INFO_NETPCI, value);
		case HW_I915:
			return sysctl_report(KERNEL_INFO_I915, value);
		case HW_AUDIOPCI:
			return sysctl_report(KERNEL_INFO_AUDIOPCI, value);
		case HW_MACHINE:
		case HW_MACHINE_ARCH:
			text = KERNEL_MACHINE;
			break;
		case HW_NCPU:
			value->number.integer = (int32_t)smp_online_count();
			break;
		case HW_BYTEORDER:
			value->number.integer = 1234;
			break;
		case HW_PAGESIZE:
			value->number.integer = PMM_PAGE_SIZE;
			break;
		case HW_PHYSMEM:
			if (pmm_usable_pages() > UINT64_MAX / PMM_PAGE_SIZE)
				return EOVERFLOW;
			value->number.wide = pmm_usable_pages() * PMM_PAGE_SIZE;
			value->data = &value->number.wide;
			value->size = sizeof(value->number.wide);
			return 0;
		default:
			return ENOENT;
		}
	} else {
		return ENOENT;
	}
	if (text == NULL) {
		value->data = &value->number.integer;
		value->size = sizeof(value->number.integer);
		return 0;
	}
	value->data = text;
	value->size = strlen(text) + 1;
	return 0;
}

static struct interrupt_frame *sysctl_copy_result(
    struct interrupt_frame *frame, const struct sysctl_value *value)
{
	struct address_space *space = vmm_active_address_space();
	uint64_t capacity = 0;
	if (frame->r10 == 0) {
		if (frame->rdx != 0)
			syscall_error(frame, EFAULT);
		else
			frame->rax = 0;
		return frame;
	}
	if (!vmm_validate_user_write(space, frame->r10, sizeof(capacity)) ||
	    (frame->rdx != 0 && !vmm_copy_from_user(space, &capacity,
				    frame->r10, sizeof(capacity)))) {
		syscall_error(frame, EFAULT);
		return frame;
	}
	uint64_t amount = frame->rdx == 0	   ? value->size
			  : capacity < value->size ? capacity
						   : value->size;
	if (frame->rdx != 0 && amount != 0 &&
	    !vmm_copy_to_user(space, frame->rdx, value->data, (size_t)amount)) {
		syscall_error(frame, EFAULT);
		return frame;
	}
	if (!vmm_copy_to_user(space, frame->r10, &amount, sizeof(amount))) {
		syscall_error(frame, EFAULT);
		return frame;
	}
	if (frame->rdx != 0 && capacity < value->size)
		syscall_error(frame, ENOMEM);
	else
		frame->rax = 0;
	return frame;
}

static struct interrupt_frame *syscall_sysctl(struct interrupt_frame *frame)
{
	int name[2];
	struct sysctl_value value = {0};
	if (frame->rsi != 2) {
		syscall_error(frame, EINVAL);
		return frame;
	}
	if (!vmm_copy_from_user(
		vmm_active_address_space(), name, frame->rdi, sizeof(name))) {
		syscall_error(frame, EFAULT);
		return frame;
	}
	if (name[0] == CTL_NET && name[1] == NET_WLAN) {
		struct wlan_request req = {0};
		struct address_space *space = vmm_active_address_space();
		int error = 0;
		if (frame->r8 || frame->r9) {
			struct os_credentials cred;
			uint64_t capacity;
			if (!process_current_credentials(&cred) || cred.effective_uid)
				error = EPERM;
			else if (frame->r9 != sizeof(req))
				error = EINVAL;
			else if (!vmm_copy_from_user(space, &req, frame->r8, sizeof(req)) ||
			    !vmm_copy_from_user(space, &capacity, frame->r10, sizeof(capacity)) ||
			    !vmm_validate_user_write(space, frame->r10, sizeof(capacity)) ||
			    !vmm_validate_user_write(space, frame->rdx, sizeof(struct wlan_status)))
				error = EFAULT;
			else if (capacity < sizeof(struct wlan_status) ||
			    req.action > WLAN_DISCONNECT || req.length > sizeof(req.ssid) ||
			    (req.action == WLAN_CONNECT && (!req.length || req.security > WLAN_PSK)))
				error = EINVAL;
		}
		struct wlan_status *out = error ? NULL : kheap_alloc(sizeof(*out));
		if (!error && !out)
			error = ENOMEM;
		if (out) {
			memset(out, 0, sizeof(*out));
			if (!kernel_wlan_control(&req, out))
				error = ENXIO;
		}
		for (size_t i = 0; i < sizeof(req); i++)
			((volatile uint8_t *)&req)[i] = 0;
		if (error)
			syscall_error(frame, error);
		else {
			value.data = out;
			value.size = sizeof(*out);
			frame = sysctl_copy_result(frame, &value);
		}
		if (out)
			kheap_free(out);
		return frame;
	}
	// writes must not cause even a read only snapshot to enumerate
	// hardware
	if (frame->r8 != 0 || frame->r9 != 0) {
		syscall_error(frame, frame->r8 ? EPERM : EINVAL);
		return frame;
	}
	// Report a stable upper bound. New locks can register between a
	// size query and the data read. Avoid allocating on the sizing path.
	if (name[0] == CTL_KERN && name[1] == KERN_LOCKPROF && !frame->rdx) {
		value.size = sizeof(struct os_lockprof_info);
		if (lockprof_enabled())
			value.size += 2 * WITNESS_CAPACITY * sizeof(struct os_lockprof_record);
		return sysctl_copy_result(frame, &value);
	}
	int error = sysctl_value(name, &value);
	if (error)
		syscall_error(frame, error);
	else
		frame = sysctl_copy_result(frame, &value);
	if (value.allocated != NULL)
		kheap_free(value.allocated);
	return frame;
}
static uint64_t
errno_from_module(enum kernel_module_error error)
{
	switch (error) {
	case KERNEL_MODULE_OK: return 0;
	case KERNEL_MODULE_NO_MEMORY: return 12U;
	case KERNEL_MODULE_ALREADY_LOADED: return 17U;
	case KERNEL_MODULE_NOT_FOUND: return 2U;
	case KERNEL_MODULE_BUSY: return 16U;
	case KERNEL_MODULE_POLICY_FULL: return ENOSPC;
	case KERNEL_MODULE_INVALID_PROOF:
	case KERNEL_MODULE_CODE_MISMATCH: return ENOEXEC;
	case KERNEL_MODULE_INIT_FAILED: return 6U;
	case KERNEL_MODULE_IO_ERROR: return 5U;
	case KERNEL_MODULE_UNSUPPORTED:
	case KERNEL_MODULE_UNSUPPORTED_RELOCATION: return 95U;
	default: return EINVAL;
	}
}

struct interrupt_frame *
syscall_system_bsp(struct interrupt_frame *frame)
{
	uint64_t number = frame->rax;

	switch (number) {
	case SYSCALL_SYSCTL:
		return syscall_sysctl(frame);
	case SYSCALL_POWER_CONTROL: {
		struct os_credentials credentials;
		if (!process_current_credentials(&credentials) ||
		    credentials.effective_uid != 0) {
			syscall_error(frame, EPERM);
			break;
		}
		if (frame->rdi != POWER_CONTROL_POWEROFF &&
		    frame->rdi != POWER_CONTROL_REBOOT) {
			syscall_error(frame, EINVAL);
			break;
		}
		int result = vfs_sync_all();
		int flush_error = block_flush_all();
		if (!result)
			result = flush_error;
		if (result != 0) {
			syscall_error(frame, errno_from_kernel(result));
			break;
		}
		if (frame->rdi == POWER_CONTROL_POWEROFF)
			acpi_poweroff();
		else
			arch_reboot();
		// a completed firmware transition does not return to its caller
		syscall_error(frame, EIO);
		break;
	}
	case SYSCALL_KLDLOAD:
		{
			char path[VFS_PATH_MAX], canonical[VFS_PATH_MAX];
			char name[KERNEL_MODULE_NAME_MAX + 1U];
			struct os_credentials credentials;
			struct fd_object *file = NULL;
			size_t name_length;
			int result;
			enum kernel_module_error module_error;
			if (!process_current_credentials(&credentials) ||
			    credentials.effective_uid != 0) {
				syscall_error(frame, 1U);
				break;
			}
			result = copy_user_string(frame->rdi, path, sizeof(path));
			if (result == 0)
				result = process_resolve_path(path, canonical,
				    sizeof(canonical));
			if (result != 0) {
				syscall_error(frame, errno_from_kernel(result));
				break;
			}
			name_length = strlen(canonical);
			while (name_length != 0 && canonical[name_length - 1U] != '/')
				name_length--;
			{
				size_t begin = name_length;
				name_length = strlen(canonical) - begin;
				if (name_length > 3U &&
				    canonical[begin + name_length - 3U] == '.' &&
				    canonical[begin + name_length - 2U] == 'k' &&
				    canonical[begin + name_length - 1U] == 'o')
					name_length -= 3U;
				if (name_length == 0 || name_length > KERNEL_MODULE_NAME_MAX) {
					syscall_error(frame, EINVAL);
					break;
				}
				memcpy(name, canonical + begin, name_length);
				name[name_length] = '\0';
			}
			result = vfs_open_as(canonical, OS_O_RDONLY, 0, 0, 0, &file);
			if (result != 0) {
				syscall_error(frame, errno_from_kernel(result));
				break;
			}
			module_error = kernel_module_load_file(name, file);
			fd_object_put(file);
			if (module_error != KERNEL_MODULE_OK)
				syscall_error(frame, errno_from_module(module_error));
			else
				frame->rax = 0;
		}
		break;
	case SYSCALL_KLDUNLOAD:
		{
			char name[KERNEL_MODULE_NAME_MAX + 1U];
			struct os_credentials credentials;
			enum kernel_module_error module_error;
			int result;
			if (!process_current_credentials(&credentials) ||
			    credentials.effective_uid != 0) {
				syscall_error(frame, 1U);
				break;
			}
			result = copy_user_string(frame->rdi, name, sizeof(name));
			if (result != 0) {
				syscall_error(frame, (uint64_t)-result);
				break;
			}
			module_error = kernel_module_unload(name);
			if (module_error != KERNEL_MODULE_OK)
				syscall_error(frame, errno_from_module(module_error));
			else
				frame->rax = 0;
		}
		break;
	default:
		syscall_error(frame, ENOSYS);
		break;
	}
	return frame;
}
