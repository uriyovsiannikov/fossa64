# Sleepable kernel locks

Include `kernel/sync.h`. Zero initialization, the static initializers and
the init functions are equivalent. Keep objects alive until every user
has returned, including signaled waiters still reacquiring a mutex.
Reinitialize only after all users have stopped.

Blocking calls require a kernel worker with interrupts and preemption
enabled and no held spinlocks. Bootstrap code after scheduler initialization
may use try operations and release its own locks. Interrupt handlers
share the interrupted thread identity and must never act as lock owners.
These locks do not identify user processes or serialize syscalls on
behalf of different processes sharing a bootstrap thread.

## Worker scheduling

For a worker pinned to one CPU, use `thread_create_on_cpu` for normal
priority or `thread_create_prio` with `THREAD_PRIO_LOW`, `THREAD_PRIO_NORMAL`
or `THREAD_PRIO_HIGH`. Each CPU maintains three FIFO queues. After eight
dispatches a waiting head takes precedence over fresh work. The oldest
overdue head wins, with ties going to the lower priority class.

Use `thread_create_unbound(entry, argument, priority)` when the worker
can run on any CPU. It samples online kernel queues, preferring an AP on
ties. The queued bootstrap thread counts in place of a running worker.
The snapshot excludes sleeping workers and user processes. Concurrent
creators can select the same CPU.

An idle CPU checking `scheduler_has_work()` can take one ready unbound
worker from a CPU with at least two runnable workers. Both queues are
locked in ascending CPU order. The worker keeps its priority and wait
age. The previous CPU publishes the saved stack after switching away,
including when a remote wakeup races with sleep. Mutex and rwlock
ownership and handoff pin a worker. For other CPU-local state, disable
preemption before looking up the CPU and release the guard after the
last access. Keep workers with permanent CPU dependencies pinned.

The local APIC timer checks worker priorities every tick (100 Hz). A higher
priority ready thread can interrupt the slice at the next tick. After two
ticks the worker rejoins its queue and can win another slice. Voluntary
`thread_yield()` gives a different ready thread a turn if one exists.
Bootstrap contexts enter the worker scheduler at explicit safe points.
User process scheduling remains separate.

### User process placement

The BSP dispatches eligible user contexts to online APs with free slots.
Each ready or running user context and each runnable kernel worker counts
as one unit of load. Completed and reserved slots consume space only.
Among equally loaded APs the last AP to run the context wins, otherwise
selection rotates. This is soft affinity per execution context. Syscall
continuations and pending retries that require the BSP stay there.

Idle APs prefer the busiest source with a ready frame and a load gap of
at least two. The receiver reserves a free slot, claims a RUNNABLE frame
and samples both loads again before publishing the transfer. The BSP can
take a lone ready frame when it has no local work. Queue samples are
hints. Atomic slot transitions protect the stack and address space.

Run `make user-balance-check` for deterministic placement and reservation
tests. Set `MUSL_CHECK_CPUS=4` with `make musl-check` for multi-AP fork,
pthread and syscall tests under QEMU. The default is two virtual CPUs.

Use paired `thread_preempt_disable()` and `thread_preempt_enable()` only
in workers with interrupts enabled. The outermost enable handles deferred
rescheduling. These sections allow device IRQs and do not exclude other
CPUs. Never sleep, yield or exit inside one. A mutex does not disable
preemption. Workers executing on APs must limit VMM changes to the heap.

`make scheduler-check` boots a test kernel on four QEMU CPUs. A pinned
worker occupies the source CPU until an unbound worker resumes on a
different CPU with its original thread identity and stack data. Two pairs
of pinned workers exchange turns without yielding on the BSP and one AP.
A high-priority BSP worker then waits for a low-priority AP owner and
the AP verifies both boost and restoration. The check also verifies
writeback on disposable NVMe and AHCI disks.

### User priorities

Use `nice -n 5 command` to add five to the inherited nice value. The
default increment is ten. `renice 8 -p 123` sets PID 123 to eight,
and `renice -n 2 -p 123` adds two. The NI column in `ps` shows the
base nice value. A dash means the lookup failed after the snapshot.

Nice ranges from -20 (highest priority) through 19. Threads of one PID
share it. Fork copies it and exec retains it. Root can raise priority.
Other callers can only increase the nice value or leave it unchanged
for processes whose real or effective UID matches their effective UID.
Only PRIO_PROCESS is implemented. PID zero denotes the caller.
Native GETPRIORITY returns 20 minus nice. Musl converts this to the
signed value, so clear errno before interpreting a result of -1.

Each user context tracks its last dispatch tick and recent user CPU
ticks. Each elapsed second halves the recent count on the next timer
charge. It saturates at 100. A reschedule IPI does not charge a tick.
The scheduler picks the smallest of the following scores on a local
queue, rotating ties in queue order.

    4 * last_run + 2 * (nice + 20) + recent / 4

This gives a waiting or newly awakened context an advantage over a
recently dispatched CPU user. Scores determine order under contention,
without reserving a fixed CPU percentage. AP slots cache the score at
publication, so a renice can take until the next publication to appear
in an AP queue. Run `MUSL_CHECK_CPUS=1 make musl-check` with OVMF_CODE
set to test two competing processes on the same virtual CPU.

### Monitoring scheduler activity

Run `uptime` for elapsed time since the kernel timer started and the
1, 5 and 15 minute load averages. The UTC clock is included when available.
The same elapsed time and averages appear in `top`. A load of 2.00 means
two runnable contexts on average across the whole system. Compare this
with the number of online CPUs to estimate CPU demand.

The BSP samples ready and running user threads and kernel workers on
each timer tick. It counts user threads from the process table, including
AP assignments once. Worker counts use per-CPU queue snapshots. Sleeping
threads, zombies and idle bootstrap contexts contribute nothing. A remote
queue may change while sampled. Once per second the kernel smooths the
mean of that second's samples with exponential time constants of 60, 300
and 900 seconds, starting at zero. Short intervals of work can round
to 0.00 on the display.

Use `getloadavg(values, 3)` from user space or read the `vm.loadavg`
sysctl and divide each `ldavg` entry by `fscale`. The `kern.uptime_ns`
sysctl returns elapsed nanoseconds. Run `make loadavg-check` to compare
the integer implementation against exponential reference curves.

Run `top` in a terminal. The first interval is 250 ms and subsequent
intervals default to two seconds. Press `c` for CPU usage, `m` for
resident memory, `p` for PID order and `q` to quit. Sorting reuses the
last sample. For three reports one second apart with ten rows each, use
`top -b -d 3 -s 1 -n 10 -o res`. Redirected output defaults to one report.

The read-only `kern.cp_times` sysctl provides cumulative timer samples
per online logical CPU. User samples interrupt user code. Idle samples
wake a halted CPU in the common interrupt wait routine. Other samples
count as system time. Short bursts between timer ticks may be missed.

The separate `kern.proc.stats` sysctl reports one row per PID. THR counts
live threads, NI is the base nice value and RES(K) counts mapped resident
pages in KiB. Shared pages count in each mapping. The system memory line
uses usable physical memory and free pages, so adding process rows will
not reproduce that line. UTIME and CPU% measure user time across threads.
One full CPU is 100%, so a multithreaded process can exceed 100%.
CPU samples survive exec and start at zero on fork. The display uses
the BSP tick interval for process percentages. The two sysctls are
sampled separately and may differ by a tick at the interval boundary.

### Virtual memory and system activity

Run `vmstat` for one report, `vmstat 2 5` for five reports two seconds
apart, or `vmstat -w 2` to continue until interrupted. The first row
uses elapsed time since kernel timer startup. Subsequent rows use the
actual time between snapshots. Queue depths and free memory are current
in every row. Use `vmstat -s` for cumulative event counts and page totals.

| Column | Meaning |
| --- | --- |
| r | Running and ready user threads and kernel workers |
| b | Blocked user threads, including sleepers |
| freeK | Free physical memory in KiB |
| alloc, free | Physical pages allocated and released per second |
| flt | Page fault exceptions per second |
| read, write | Successful block reads and writes in KiB per second |
| in | Interrupts per second, including timer and interprocessor interrupts |
| call | System call entries per second |
| cs | Kernel stack switches and changes of user TID per CPU, summed per second |
| us, sy, id | User, system and idle shares of all CPU timer samples in percent |

The read-only `vm.stats` sysctl returns a versioned `struct os_vmstat`.
Subsystems sample their own counters independently. A contiguous PMM
allocation counts its pages, including pages used by the kernel. A page
fault need not cause disk I/O. Disk totals cover parent block devices,
including memory-backed devices and filesystem metadata. Partition
forwarding, cache hits, failed transfers, flushes and discards add no
extra bytes. A single block request may become multiple DMA commands.
A renewed slice on the same thread adds no switch. NMI, spurious vectors
and exceptions are excluded from the interrupt column.

### Per-device I/O

Run `iostat` for one row per whole disk. Use `iostat -x nvme0n1 1 5`
for five extended samples of one device, or `iostat -w 2 -c 3` for three
reports on all disks. An interval without a count repeats until interrupted.
The first report averages events over kernel uptime. Later reports compare
successive samples of the same disk name using elapsed nanoseconds.

| Column | Meaning |
| --- | --- |
| IOPS | Successful block reads and writes per second |
| rKiB/s, wKiB/s | Read and write throughput in KiB per second |
| r_us, w_us | Mean elapsed microseconds per completed successful read or write |
| %busy | Percentage of time with any read or write outstanding |
| r/s, w/s | Separate read and write operation rates |
| act | Requests in progress at the snapshot |
| err/s | Failed driver reads and writes per second |

The last four columns require `-x`. A dash indicates no completed operation
of that type. The read-only `hw.diskstats` sysctl exports cumulative
`struct os_diskstats` records. The block layer times the whole driver call,
including any internal queueing and DMA splitting. Latency is charged on
completion. Busy time includes failed and unfinished requests and counts
overlapping intervals once. It measures block-layer activity, which can
differ from hardware utilization. The clock falls back to scheduler ticks
when no calibrated TSC is available.

Partitions contribute to their parent disk. Invalid requests rejected before
driver entry, flushes and discards are excluded. The live image appears as
`ram0`. Use `make discard-check` for simulated overlap and error tests and
`make storage-dma-check` for QEMU NVMe and AHCI counter comparisons.

## Mutexes and condition variables

`mtx_lock` hands ownership to the highest effective priority waiter,
preserving FIFO order among equals. `mtx_trylock` never donates and
fails while the mutex is owned or reserved for a waiter. `mtx_owned`
reports ownership by the calling thread. Recursive acquisition and
unlocking another thread's mutex return false. A kernel worker exiting
with an outstanding lock triggers a panic.

Each contested mutex lends its highest waiting priority to the owner.
`thread_priority_current()` reports the greater of the base priority and
all current loans. Releasing one mutex removes only its contribution.
A worker blocked on another mutex passes increases along the owner
chain. A mutex acquisition that would close a cycle fails before enqueue.
This check covers mutex dependencies only.

The implementation follows BSD turnstile principles with queue state
embedded in the mutex and no heap allocation on contention. A shared
spinlock serializes the donation graph. Lock order is the mutex queue
guard, the graph lock, then one CPU queue lock at a time. Uncontended
operations skip the graph lock. Handoff scans the current waiters to
account for late priority changes. A queued owner moves to the tail
of its new priority queue. Running workers observe priority changes at
timer checks or scheduling points. This provides no real-time deadline.

A producer changes the predicate under the mutex, then signals one
waiter with `cv_signal` or all with `cv_broadcast`. The former reports
whether a waiter was selected, the latter returns the count. Notifications
are not stored. A consumer always retests the predicate.

```c
static struct mtx lock = MTX_INITIALIZER;
static struct cv ready = CV_INITIALIZER;
static bool pending;

static bool
consume(void)
{
    if (!mtx_lock(&lock))
        return false;
    while (!pending) {
        if (!cv_wait(&ready, &lock)) {
            mtx_unlock(&lock);
            return false;
        }
    }
    pending = false;
    return mtx_unlock(&lock);
}
```

All simultaneous waiters on a CV use the same mutex. Invalid entry
leaves ownership unchanged. Avoid holding other mutexes across the wait.
If reacquisition would close a cycle, the wait fails without ownership. The CV guard covers mutex release and FIFO
insertion. A private sleep channel on each waiting stack handles a wake
between queue insertion and context switch. The worker reacquires the
mutex before a successful return. See `fs/vfs/writeback.c` for the BSP
producer and worker consumer.

## Reader and writer locks

Use `rw_rlock` with `rw_runlock` or `rw_wlock` with `rw_wunlock`.
The corresponding try functions are `rw_try_rlock` and `rw_try_wlock`.
`rw_rowned` and `rw_wowned` check the calling thread. Recursion, implicit
upgrades and downgrades fail. The queue grants one writer or a consecutive
group of readers. New readers cannot bypass a queued writer.

Check every acquisition result. Four distinct shared holds fit in the
thread itself. Deeper nesting can require an M_THREAD allocation with
M_NOWAIT before the queue guard is taken, even for a try operation.
Allocation failure leaves ownership unchanged. Mutex and CV waiters
need no heap storage. There are no timed waits. Priority inheritance applies
to mutex contention only. CV and reader/writer queues retain FIFO order.

## WITNESS lock order diagnostics

Add the separate word `witness` to the kernel command line in Limine for
a diagnostic boot. It is off by default. Give long-lived locks descriptive
names with `MTX_NAMED("vfs.writeback")` or `RW_NAMED("cache.index")`.
Use string literals. Unnamed locks receive a kind and a unique instance
number. Reinitializing a quiescent lock gives it a new identity on first
use, even at the same address.

Before a blocking mutex or rwlock acquisition, WITNESS tests the target
against all locks held by this kernel thread. It remembers ordering
across threads and CPUs. If the learned path is A to B to C, an attempt
to take A while holding C returns false before queueing or donating
priority. The kernel logs the rejected order and the learned path, with
long paths abbreviated. `witness_reversals()` counts sleepable lock rejections.
Callers must check acquisition results and release their existing locks.
A CV wait drops its mutex and the subsequent reacquisition is checked.

A successful try operation records ownership without imposing a blocking
order on the target. Future blocking calls still see that held lock.
FIFO readers can queue behind a writer, so both rwlock modes share one
graph vertex. The check is conservative and may reject a safe order if
another invariant prevents concurrency.

### Spinlocks

The spin graph tracks acquisition order separately on each CPU with
local maskable IRQs disabled. It detects recursion and reversed spin
dependencies before the atomic acquisition loop. The conventional
`spinlock_lock_irqsave` API has no failure return. With WITNESS enabled,
a diagnostic rejection logs the violation and halts the kernel. Use
`spinlock_checked_irqsave(&lock, &flags, "device.queue")` when the caller
can handle false and unwind. A rejection restores the incoming IRQ
state. A valid request still spins until the lock is acquired.

The diagnostic graph and console locks bypass instrumentation. Private
sleep-channel guards created on waiter stacks are also excluded. No
dependencies are inferred between spin and sleep graphs. Arbitrary
sleep events and user locks are outside both graphs.

Each graph has 256 unique instance slots per boot and 44 KiB of node
storage. Held sets use 32 bytes per kernel thread or CPU. Checking lock
order never allocates. Each graph warns once when a new instance no
longer fits. Existing checks continue, new instances go untracked.
Normal mutex cycle detection and priority inheritance remain independent.

### Read-only diagnostics

Include `<sys/sysctl.h>` and read the binary nodes with `sysctlbyname`.
Both nodes have an `os_witness_info` header. When disabled they return
only this header with `enabled == 0`.

* `kern.witness` reports the ABI version, enabled state, capacity per
  graph, record size, and each graph's registered count, exhaustion
  flag and cumulative violation count.
* `kern.witness_locks` appends `struct os_witness_lock` records in graph
  order, sleepable locks first. Identify a row by graph and ID. Rows
  retain historical counters after the instance goes out of use.
  Names are truncated to 27 characters plus a numeric suffix. Spinlocks
  default to the source expression at first acquisition.

Allocate up to `sizeof(struct os_witness_info) + 2 * info.capacity *
info.record_size` bytes using the summary and verify the returned header
and length before interpreting rows. The number of locks may grow between
queries. No kernel addresses are exported. Each row counts acquisitions,
violations, holders and pending acquisitions. Pending includes the short
interval before acquisition is confirmed as well as parked or spinning
waiters. The snapshot itself can exercise allocator locks.

## Lock profiling

Add `lockprof` to the Limine kernel command line for a profiling boot.
It shares the tracking registry with WITNESS. The order checks only run
if `witness` is also present. The default boot enables neither feature.

| Command | Output |
| --- | --- |
| `lockstat` | Ten locks with the highest cumulative wait |
| `lockstat -H` | Ten locks with the highest cumulative hold time |
| `lockstat -a` | All tracked instances ordered by wait |
| `lockstat -aH` | All tracked instances ordered by hold time |

Times are cumulative nanoseconds since profiling started. BLOCKED counts
completed acquisitions that queued for a mutex or rwlock or failed the
initial spin exchange. A failed try operation or diagnostic rejection
does not contribute. The wait ends when the caller resumes and confirms
ownership. It can include scheduling delay. A hold runs from acquisition
to release accounting, including time preempted. CV sleep splits a mutex
hold into two intervals. Shared reader intervals are independent and can
overlap. Only completed intervals contribute to totals and maxima.

The read-only `kern.lockprof` binary node returns an `os_lockprof_info`
header followed by `count` records of type `struct os_lockprof_record`.
An initial size query gives an upper bound so concurrent registration
cannot outgrow the buffer. Disabled kernels return only the header.
Use the record kind and ID together. For a mean wait divide wait_ns by
contended, and for mean hold divide hold_ns by releases, skipping zero
denominators. The kernel saturates time totals on overflow.

The clock uses the calibrated TSC when available. Worker pinning and
per-reader timestamps keep both endpoints on the same CPU. The fallback
uses 100 Hz ticks, so short waits can read zero. Profiling adds overhead
and querying the snapshot itself exercises the allocator. Totals describe
this instrumented run. The same lock exclusions and instance limits as
WITNESS apply. Check the warning about incomplete coverage before
interpreting the ranking.

## Checks

`make heap-check` includes the scheduler and synchronization tests.
The harness uses real x86-64 kernel stack switches on two host threads
with modeled CPU identity and interrupts. `make writeback-check` exercises
the VFS producer and consumer in QEMU using disposable disks.
`make scheduler-check` enables WITNESS in its guest and races two CPUs
taking the same two mutexes in opposite order. The probe requires exactly
one mutex reversal and both workers to complete. It also checks a
rejected spin acquisition, saved IRQ flags and the user-visible lock
statistics on NVMe and AHCI boots.
