# Kernel heap

Call `kheap_init()` once after the physical and virtual memory managers
are ready. `kheap_alloc(n)` returns 16-byte aligned, uninitialized storage
or NULL on failure or a zero request. There is no physical contiguity
guarantee. Use the DMA allocator for device buffers.

Pass the original pointer to `kheap_free()` exactly once. It returns false
for NULL and detected errors. The pool checks slot occupancy and a guard
at the end of the size class. Arena blocks carry boundary tags. Neither
check catches writes inside padding or stale pointers after address reuse.

## Typed kernel allocations

Include `kernel/malloc.h` to opt into the BSD spelling. Code sharing a
translation unit with libc can use `kmalloc` and `kfree` from
`kernel/heap.h` directly.

```c
struct pipe_state *p = malloc(sizeof(*p), M_PIPE, M_NOWAIT | M_ZERO);
if (!p)
    return -ENOMEM;
/* Use p, then release it with its original type. */
if (!free(p, M_PIPE))
    kernel_halt();
```

Choose exactly one mode. `M_NOWAIT` does not yield to another thread.
It can still reclaim pages and synchronize mappings. `M_WAITOK` is for
kernel workers with preemption and interrupts enabled and no locks held.
The bootstrap thread stays runnable for dispatch and idle. An invalid
context or request, including a request larger than the arena or usable
physical memory, returns NULL.

After failure the allocator registers interest and retries before parking
the caller on a sleep channel. A successful free or a PMM frame release
can wake multiple callers. They compete for available memory and recheck
the allocation. The retry checks for newly freed objects and compares
available frames with the count observed during growth so returning its
own partial allocation does not by itself keep the caller running.
There is no timeout. Another execution context must be able to release
memory. Use `M_NOWAIT` in interrupt and syscall paths.
Add `M_ZERO` to clear the requested bytes before returning.

A mismatched type returns false from `free` without releasing the object.
The legacy functions use `M_TEMP` and the nonwaiting mode.

## Allocation and reclamation

* Requests up to 1024 bytes first use one of 16 size classes. Each CPU
  owns its pools and one IRQ-safe lock. A free on another CPU takes the
  owner's lock, using the virtual address to find it before reading the
  slab. Each CPU reserves up to 16 MiB of address space on demand-paged
  backing. A class can cache one empty page per CPU.
* Larger requests and pool misses use the shared arena. A bitmap locates
  nonempty size bins. The first candidate bin may require a linear search
  among free blocks. Adjacent free blocks merge on release. A free tail
  of 16 pages or more shrinks automatically, keeping about four pages.
  Interior free blocks are reusable but remain mapped.
* `kheap_trim()` releases eligible tail pages and empty cached slabs and
  returns the number of frames released. Allocation failure triggers a
  single retry if trimming reclaimed frames. Mapping changes can require
  synchronous TLB invalidation. Do not call the allocator from an NMI.

## Read-only sysctl values

Read these as uint64_t with `sysctlbyname()`. Each query samples the
arena and each CPU separately, so values can change between samples.

| Name | Meaning |
| --- | --- |
| vm.heap_pages | Total mapped heap data pages, including spares |
| vm.heap_objects | Live allocations across both paths |
| vm.heap_poolpages | Pages mapped by the CPU pools |
| vm.heap_spares | Empty pages cached by the pools |
| vm.heap_freebytes | Free bytes in the arena, including block metadata |
| vm.heap_largest | Largest free arena block, including metadata |

### Per-type accounting

Query `vm.malloc_types` with `sysctlbyname` for the array size in bytes,
then read an array of `struct os_malloc_type` from `<sys/sysctl.h>`.
Match records by name. Each reports live objects and occupied bytes
including slot padding or arena metadata. Empty slabs, free arena blocks
and shared slab headers carry no charge.

| Record | Type | Scope |
| --- | --- | --- |
| temp | M_TEMP | Legacy and temporary allocations |
| pipe | M_PIPE | Pipe state and endpoints |
| socket | M_SOCKET | UNIX socket descriptor transfer records |
| tty | M_TTY | Pseudoterminal state and endpoints |
| ramfs | M_RAMFS | RAMFS nodes and file storage |
| thread | M_THREAD | Cooperative thread descriptors and stacks |

## Sleep channels

A zero-initialized `struct sleep_channel` must outlive all waiters and
wakers. In a kernel worker sample `thread_sleep_snapshot(&channel)`
before checking a synchronized predicate. If the predicate is false,
release its lock and call `thread_sleep(&channel, snapshot)`. A changed
generation skips the context switch. Always recheck the predicate on
return and handle false as an invalid sleeping context.

Publish the updated predicate before calling `thread_wakeup_one` for the
oldest queued waiter or `thread_wakeup` for all. Both advance the generation
even on an empty queue. No allocation is needed to park or wake a worker.
The scheduler locks the channel before the target run queue and sends
remote CPU notifications after unlocking. APs dispatch from idle and the
BSP dispatches at user return and blocked syscall safe points.

## Host checks and measurements

Run `make heap-check` for correctness and `make heap-bench` for raw timings.
The harness runs the kernel scheduler and x86-64 context switch with
modeled page mappings, interrupt masking and CPU identity. It checks FIFO
and broadcast wakeups, 10000 racing notifications, frame and object
release, and mapping rollback under pressure. It does not measure
real TLB invalidations, interrupt latency or application throughput.

The table reports median nanoseconds for 1000 pairs of 64-byte allocations
and frees on a single pinned host CPU over seven runs. The baseline uses
the test at 638922c0 with the unchanged allocator from 14344feb. The new
allocator is measured at 85268ea8. This pattern stresses the old scan
and repeatedly reuses a warm slot on the new path.

| Live objects | Baseline (ns) | New (ns) |
| ---: | ---: | ---: |
| 100 | 131239 | 22078 |
| 1000 | 1156995 | 22078 |
| 10000 | 12438421 | 22073 |

At 10000 live objects the harness counted 235 and 201 mapped data pages,
respectively. After freeing all objects without explicit trimming, the
baseline retained 235 pages and the new allocator retained one spare.
