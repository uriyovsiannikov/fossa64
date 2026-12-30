#ifndef ABI_SYSCTL_H
#define ABI_SYSCTL_H

#include <stdint.h>

// hw.diskstats returns one cumulative record per whole block device.
#define OS_DISKSTATS_VERSION 1U
struct os_diskstats {
	uint32_t version, sector_size;
	char name[32];
	uint64_t uptime_ns, busy_ns, active, errors;
	uint64_t reads, writes, read_bytes, written_bytes;
	uint64_t read_ns, write_ns;
};

// vm.stats is a read-only system snapshot. Event counters are cumulative.
#define OS_VMSTAT_VERSION 1U
struct os_vmstat {
	uint32_t version, page_size;
	uint64_t uptime_ns, runnable, blocked;
	uint64_t usable_pages, free_pages, allocated_total, freed_total;
	uint64_t faults, interrupts, syscalls, kernel_switches, user_switches;
	uint64_t reads, writes, read_bytes, written_bytes;
	uint64_t user_ticks, system_ticks, idle_ticks;
};

// vm.loadavg exposes the 1, 5 and 15 minute means in units of fscale.
struct os_loadavg {
	uint32_t ldavg[3], fscale;
};

// kern.cp_times returns one record per online logical CPU.
struct os_cpu_time {
	uint32_t id, hz;
	uint64_t user, system, idle;
};

// kern.witness returns this header. kern.witness_locks appends the
// sleep and spin records, in that order. IDs are local to each graph.
#define OS_WITNESS_VERSION 1U
#define OS_WITNESS_MTX 1U
#define OS_WITNESS_RW 2U
#define OS_WITNESS_SPIN 3U
struct os_witness_graph {
	uint32_t count, exhausted;
	uint64_t violations;
};
struct os_witness_info {
	uint32_t version, enabled, capacity, record_size;
	struct os_witness_graph sleep, spin;
};
struct os_witness_lock {
	char name[32];
	uint32_t id, kind, holders, waiting;
	uint64_t acquisitions, violations;
};

// kern.lockprof returns a header followed by count complete records.
#define OS_LOCKPROF_VERSION 1U
struct os_lockprof_info {
	uint32_t version, enabled, capacity, record_size;
	uint32_t count, exhausted, tick_fallback, reserved;
};
struct os_lockprof_record {
	char name[32];
	uint32_t id, kind;
	uint64_t acquisitions, contended, releases;
	uint64_t wait_ns, max_wait_ns, hold_ns, max_hold_ns;
};

// vm.malloc_types returns an array of these records.
struct os_malloc_type {
	char name[16];
	uint64_t objects;
	uint64_t bytes;
};

#define CTL_MAXNAME 2U
#define OS_SYSCTL_REPORT_MAX 16384U
#define CTL_KERN 1
#define CTL_VM 2
#define CTL_HW 6
#define CTL_NET 4

enum os_sysctl_kind {
	OS_SYSCTL_STRING,
	OS_SYSCTL_INT32,
	OS_SYSCTL_UINT64,
	OS_SYSCTL_BYTES
};

// one registry for the numeric MIB, public names and value types.
// vm.freepages is a native 64 bit count of currently free physical frames
#define OS_SYSCTL_NODES(X) \
	X(KERN_OSTYPE, CTL_KERN, 1, "kern.ostype", OS_SYSCTL_STRING) \
	X(KERN_OSRELEASE, CTL_KERN, 2, "kern.osrelease", OS_SYSCTL_STRING) \
	X(KERN_VERSION, CTL_KERN, 4, "kern.version", OS_SYSCTL_STRING) \
	X(KERN_HOSTNAME, CTL_KERN, 10, "kern.hostname", OS_SYSCTL_STRING) \
	X(KERN_PROC_ALL, CTL_KERN, 14, "kern.proc.all", OS_SYSCTL_BYTES) \
	X(KERN_MAXFILESPERPROC, CTL_KERN, 28, "kern.maxfilesperproc", OS_SYSCTL_INT32) \
	X(KERN_BOOTARGS, CTL_KERN, 38, "kern.bootargs", OS_SYSCTL_STRING) \
	X(KERN_DRIVERAPI, CTL_KERN, 39, "kern.driverapi", OS_SYSCTL_INT32) \
	X(KERN_MODULES, CTL_KERN, 40, "kern.modules", OS_SYSCTL_STRING) \
	X(KERN_UPTIME_NS, CTL_KERN, 41, "kern.uptime_ns", OS_SYSCTL_UINT64) \
	X(KERN_PCC, CTL_KERN, 42, "kern.pcc", OS_SYSCTL_BYTES) \
	X(KERN_PCC_EXEC, CTL_KERN, 43, "kern.pcc_exec", OS_SYSCTL_BYTES) \
	X(KERN_WITNESS, CTL_KERN, 44, "kern.witness", OS_SYSCTL_BYTES) \
	X(KERN_WITNESS_LOCKS, CTL_KERN, 45, "kern.witness_locks", OS_SYSCTL_BYTES) \
	X(KERN_LOCKPROF, CTL_KERN, 46, "kern.lockprof", OS_SYSCTL_BYTES) \
	X(KERN_CP_TIMES, CTL_KERN, 47, "kern.cp_times", OS_SYSCTL_BYTES) \
	X(KERN_PROC_STATS, CTL_KERN, 48, "kern.proc.stats", OS_SYSCTL_BYTES) \
	X(HW_CPUINFO, CTL_HW, 20, "hw.cpuinfo", OS_SYSCTL_STRING) \
	X(HW_PCI, CTL_HW, 21, "hw.pci", OS_SYSCTL_STRING) \
	X(HW_USB, CTL_HW, 22, "hw.usb", OS_SYSCTL_STRING) \
	X(HW_DISKS, CTL_HW, 23, "hw.disks", OS_SYSCTL_STRING) \
	X(HW_DISKSTATS, CTL_HW, 27, "hw.diskstats", OS_SYSCTL_BYTES) \
	X(HW_NETPCI, CTL_HW, 24, "hw.netpci", OS_SYSCTL_STRING) \
	X(HW_AUDIOPCI, CTL_HW, 25, "hw.audiopci", OS_SYSCTL_STRING) \
	X(HW_I915, CTL_HW, 26, "hw.i915", OS_SYSCTL_STRING) \
	X(NET_INTERFACE, CTL_NET, 1, "net.interface", OS_SYSCTL_STRING) \
	X(NET_IPV4_CONFIG, CTL_NET, 2, "net.inet.ip.config", OS_SYSCTL_BYTES) \
	X(NET_WLAN, CTL_NET, 4, "net.wlan", OS_SYSCTL_BYTES) \
	X(NET_PCC, CTL_NET, 5, "net.pcc", OS_SYSCTL_STRING) \
	X(NET_IPV4_DNS, CTL_NET, 3, "net.inet.ip.dns", OS_SYSCTL_BYTES) \
	X(VM_FREEPAGES, CTL_VM, 1, "vm.freepages", OS_SYSCTL_UINT64) \
	X(VM_TEXTPAGES, CTL_VM, 2, "vm.textpages", OS_SYSCTL_UINT64) \
	X(VM_TEXTREFS, CTL_VM, 3, "vm.textrefs", OS_SYSCTL_UINT64) \
	X(VM_HEAP_PAGES, CTL_VM, 4, "vm.heap_pages", OS_SYSCTL_UINT64) \
	X(VM_HEAP_OBJECTS, CTL_VM, 5, "vm.heap_objects", OS_SYSCTL_UINT64) \
	X(VM_HEAP_POOLPAGES, CTL_VM, 6, "vm.heap_poolpages", OS_SYSCTL_UINT64) \
	X(VM_HEAP_SPARES, CTL_VM, 7, "vm.heap_spares", OS_SYSCTL_UINT64) \
	X(VM_HEAP_FREEBYTES, CTL_VM, 8, "vm.heap_freebytes", OS_SYSCTL_UINT64) \
	X(VM_HEAP_LARGEST, CTL_VM, 9, "vm.heap_largest", OS_SYSCTL_UINT64) \
	X(VM_MALLOC_TYPES, CTL_VM, 10, "vm.malloc_types", OS_SYSCTL_BYTES) \
	X(VM_LOADAVG, CTL_VM, 11, "vm.loadavg", OS_SYSCTL_BYTES) \
	X(VM_STATS, CTL_VM, 12, "vm.stats", OS_SYSCTL_BYTES) \
	X(HW_MACHINE, CTL_HW, 1, "hw.machine", OS_SYSCTL_STRING) \
	X(HW_NCPU, CTL_HW, 3, "hw.ncpu", OS_SYSCTL_INT32) \
	X(HW_BYTEORDER, CTL_HW, 4, "hw.byteorder", OS_SYSCTL_INT32) \
	X(HW_PHYSMEM, CTL_HW, 5, "hw.physmem", OS_SYSCTL_UINT64) \
	X(HW_PAGESIZE, CTL_HW, 7, "hw.pagesize", OS_SYSCTL_INT32) \
	X(HW_MACHINE_ARCH, CTL_HW, 11, "hw.machine_arch", OS_SYSCTL_STRING)

enum os_sysctl_leaf {
#define OS_SYSCTL_LEAF(symbol, group, value, name, kind) symbol = value,
	OS_SYSCTL_NODES(OS_SYSCTL_LEAF)
#undef OS_SYSCTL_LEAF
};

#endif
