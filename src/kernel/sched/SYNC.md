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

Workers stay pinned to their CPU. Use `thread_create_on_cpu` for normal
priority or `thread_create_prio` with `THREAD_PRIO_LOW`, `THREAD_PRIO_NORMAL`
or `THREAD_PRIO_HIGH`. Each CPU maintains three FIFO queues. After eight
dispatches a waiting head takes precedence over fresh work. The oldest
overdue head wins, with ties going to the lower priority class.

The local APIC timer checks worker priorities every tick (100 Hz). A higher
priority ready thread can interrupt the slice at the next tick. After two
ticks the worker rejoins its queue and can win another slice. Voluntary
`thread_yield()` gives a different ready thread a turn if one exists.
Bootstrap contexts enter the worker scheduler at explicit safe points.
User process scheduling remains separate.

Use paired `thread_preempt_disable()` and `thread_preempt_enable()` only
in workers with interrupts enabled. The outermost enable handles deferred
rescheduling. These sections allow device IRQs and do not exclude other
CPUs. Never sleep, yield or exit inside one. A mutex does not disable
preemption. Workers executing on APs must limit VMM changes to the heap.

`make scheduler-check` boots a test kernel on four QEMU CPUs. Two pairs
of pinned workers exchange turns without yielding on the BSP and one AP.
A high-priority BSP worker then waits for a low-priority AP owner and
the AP verifies both boost and restoration. The check also verifies
writeback on disposable NVMe and AHCI disks.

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

## Checks

`make heap-check` includes the scheduler and synchronization tests.
The harness uses real x86-64 kernel stack switches on two host threads
with modeled CPU identity and interrupts. `make writeback-check` exercises
the VFS producer and consumer in QEMU using disposable disks.
