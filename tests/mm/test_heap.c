// Host PMM/VMM model. Guard unmapped pages so stale accesses fault.
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#include "kernel/malloc.h"
#include "kernel/scheduler.h"
#include "kernel/sync.h"
#include "kernel/pmm.h"
#include "kernel/smp.h"
#include "kernel/vmm.h"
#include "kernel/timer.h"

#define P PMM_PAGE_SIZE
#define PAGES 8192
static unsigned char *arena;
static uint64_t mapping[PAGES];
static bool busy[PAGES];
static unsigned pages, budget = PAGES;
static int fail_alloc = -1, fail_map = -1;
static struct address_space kernel;
static _Thread_local struct smp_cpu cpu;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static struct smp_cpu ap;
static uint64_t clock_ns;
uint64_t timer_tsc_frequency(void) { return 1000000000; }
static _Thread_local unsigned *sample_event;
void signal_next_sample(unsigned *event) { sample_event = event; }

uint64_t
timer_monotonic_ns(void)
{
	uint64_t now = __atomic_load_n(&clock_ns, __ATOMIC_RELAXED);
	if (sample_event) {
		__atomic_store_n(sample_event, 1, __ATOMIC_RELEASE);
		sample_event = NULL;
	}
	return now;
}
void advance_ns(uint64_t ns) { __atomic_add_fetch(&clock_ns, ns, __ATOMIC_RELAXED); }
static unsigned kicks;

uint64_t
pmm_free_pages(void)
{
	pthread_mutex_lock(&lock);
	unsigned available = budget - pages;
	pthread_mutex_unlock(&lock);
	return available;
}

uint64_t pmm_usable_pages(void) { return PAGES; }
size_t smp_online_count(void) { return 2; }
size_t smp_discovered_count(void) { return 2; }
struct smp_cpu *smp_cpu_at(size_t id) { return id ? &ap : &cpu; }
bool smp_kick_cpu(size_t id) { assert(id == 1); kicks++; return true; }
static _Thread_local bool secondary;
bool smp_kick_bsp(void) { return secondary; }

bool
smp_run_on_all_cpus(smp_work_function fn, void *arg)
{
	fn(arg);
	secondary = true;
	fn(arg);
	secondary = false;
	return true;
}

void klog(const char *s) { fputs(s, stderr); }
_Noreturn void kernel_halt(void) { abort(); }
struct smp_cpu *smp_current_cpu(void) { return secondary ? &ap : &cpu; }
struct address_space *vmm_kernel_address_space(void) { return &kernel; }
uint64_t vmm_heap_start(void) { return (uintptr_t)arena; }
uint64_t vmm_heap_end(void) { return (uintptr_t)arena + PAGES * P; }

bool
pmm_alloc_page(uint64_t *p)
{
	pthread_mutex_lock(&lock);
	if (pages == budget) {
		pthread_mutex_unlock(&lock);
		return false;
	}
	if (fail_alloc > 0)
		fail_alloc--;
	else if (!fail_alloc) {
		pthread_mutex_unlock(&lock);
		return false;
	}
	for (unsigned i = 0; i < PAGES; i++) {
		if (!busy[i]) {
			busy[i] = true;
			pages++;
			*p = (i + 1) * P;
			pthread_mutex_unlock(&lock);
			return true;
		}
	}
	pthread_mutex_unlock(&lock);
	return false;
}

bool
pmm_free_page(uint64_t p)
{
	pthread_mutex_lock(&lock);
	unsigned i = p / P - 1;
	assert(i < PAGES && busy[i] && pages);
	busy[i] = false;
	pages--;
	pthread_mutex_unlock(&lock);
	kheap_pages_available();
	return true;
}

static unsigned
index_of(struct address_space *as, uint64_t va)
{
	assert(as == &kernel && va >= vmm_heap_start() && va < vmm_heap_end() && !(va % P));
	return (va - vmm_heap_start()) / P;
}

bool
vmm_map_page(struct address_space *as, uint64_t va, uint64_t pa, unsigned flags)
{
	unsigned i = index_of(as, va);
	assert(flags == VMM_WRITE && !mapping[i]);
	if (fail_map == 0)
		return false;
	if (fail_map > 0)
		fail_map--;
	assert(!mprotect((void *)va, P, PROT_READ | PROT_WRITE));
	mapping[i] = pa;
	return true;
}

bool
vmm_unmap_page(struct address_space *as, uint64_t va, uint64_t *pa)
{
	unsigned i = index_of(as, va);
	assert(mapping[i]);
	*pa = mapping[i];
	mapping[i] = 0;
	assert(!mprotect((void *)va, P, PROT_NONE));
	return true;
}

static uint64_t
now(void)
{
	struct timespec t;
	assert(!clock_gettime(CLOCK_MONOTONIC, &t));
	return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static void
bench(void)
{
	static void *objects[10000];
	unsigned live = 0;
	for (unsigned n = 100; n <= 10000; n *= 10) {
		while (live < n) {
			objects[live] = kheap_alloc(64);
			assert(objects[live]);
			live++;
		}
		printf("%u", live);
		for (unsigned pass = 0; pass < 7; pass++) {
			uint64_t start = now();
			for (unsigned i = 0; i < 1000; i++) {
				void *p = kheap_alloc(64);
				assert(p && kheap_free(p));
			}
			printf(",%llu", (unsigned long long)(now() - start));
		}
		puts("");
	}
	printf("pages,%u", pages);
	while (live)
		assert(kheap_free(objects[--live]));
	printf(",%u\n", pages);
}

static void
basic(void)
{
	assert(!kheap_alloc(0) && !kheap_alloc(SIZE_MAX) && !kheap_free(NULL));
	fail_map = 2;
	assert(!kheap_alloc(8 * P) && pages == 0);
	fail_map = -1;
	fail_alloc = 3;
	assert(!kheap_alloc(8 * P) && pages == 0);
	fail_alloc = -1;
	static const size_t sizes[] = {1, 15, 16, 17, 48, 64, 127, 256, 511, 1024,
	    1025, 2047, 4095, 4096, 4097, 65536, 1048576};
	void *objects[sizeof(sizes) / sizeof(*sizes)];
	for (unsigned i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
		objects[i] = kheap_alloc(sizes[i]);
		assert(objects[i] && !((uintptr_t)objects[i] & 15));
		memset(objects[i], i + 1, sizes[i]);
	}
	for (unsigned parity = 0; parity < 2; parity++) {
		for (unsigned i = parity; i < sizeof(sizes) / sizeof(*sizes); i += 2) {
			unsigned char *p = objects[i];
			for (size_t j = 0; j < sizes[i]; j++)
				assert(p[j] == i + 1);
			assert(!kheap_free(p + 1));
			assert(kheap_free(p) && !kheap_free(p));
		}
	}
	assert(pages <= 4 + 16); // Arena reserve and at most one spare per class.
	unsigned held = pages;
	assert(kheap_trim() == held && !pages);
	assert(!kheap_trim());
	void *pin = kheap_alloc(2048);
	void *large = kheap_alloc(64 * P);
	assert(pin && large && kheap_free(large));
	kheap_trim();
	assert(pages == 1 && kheap_free(pin));
	assert(kheap_trim() == 1 && !pages);
	// A spare on a different CPU is the only frame available for growth.
	budget = 1;
	cpu.logical_id = 1;
	void *small = kheap_alloc(48);
	assert(small && kheap_free(small) && pages == 1);
	cpu.logical_id = 0;
	pin = kheap_alloc(3000);
	assert(pin && pages == 1 && !kheap_alloc(3000));
	assert(kheap_free(pin) && kheap_trim() == 1 && !pages);
	budget = PAGES;
	puts("heap: basic checks passed");
}

// One thread per simulated CPU. Each thread also releases objects
// allocated by another CPU while the rest continue to allocate.
#define WORKERS 8
#define OBJECTS 128
static pthread_barrier_t phase;
static void *shared[WORKERS][OBJECTS];

static void *
worker(void *arg)
{
	unsigned id = (uintptr_t)arg;
	cpu.logical_id = id;
	unsigned other = (id + 1) % WORKERS;
	for (unsigned round = 0; round < 64; round++) {
		for (unsigned i = 0; i < OBJECTS; i++) {
			size_t n = 1 + (i * 73 + round * 7) % 1536;
			unsigned char *p = kheap_alloc(n);
			assert(p && !((uintptr_t)p & 15));
			memset(p, id + 1, n);
			shared[id][i] = p;
		}
		pthread_barrier_wait(&phase);
		for (unsigned i = 0; i < OBJECTS; i++) {
			unsigned char *p = shared[other][i];
			size_t n = 1 + (i * 73 + round * 7) % 1536;
			for (size_t j = 0; j < n; j++)
				assert(p[j] == other + 1);
			assert(kheap_free(p));
			void *local = kheap_alloc(64);
			assert(local && kheap_free(local));
			if (!id && i == OBJECTS / 2)
				kheap_trim();
		}
		pthread_barrier_wait(&phase);
	}
	return NULL;
}

static void
typed(void)
{
	assert(!malloc(8, M_TEMP, M_WAITOK));
	assert(!malloc(8, M_TEMP, M_NOWAIT | M_WAITOK));
	assert(!malloc(8, M_TEMP, M_ZERO));
	assert(!malloc(8, M_TYPE_COUNT, M_NOWAIT));
	assert(!malloc(SIZE_MAX, M_TEMP, M_WAITOK));
	assert(!malloc(0, M_TEMP, M_WAITOK));
	for (size_t size = 64; size <= 2048; size *= 32) {
		unsigned char *p = malloc(size, M_TTY, M_NOWAIT);
		assert(p && !free(p, M_PIPE) && !kheap_free(p));
		struct kheap_stats stats;
		kheap_get_stats(&stats);
		assert(stats.usage[M_TTY].objects == 1 && stats.usage[M_TTY].bytes >= size);
		assert(!stats.usage[M_PIPE].objects);
		memset(p, 0xab, size);
		cpu.logical_id = 1;
		assert(free(p, M_TTY));
		cpu.logical_id = 0;
		kheap_get_stats(&stats);
		assert(!stats.usage[M_TTY].objects && !stats.usage[M_TTY].bytes);
		p = malloc(size, M_PIPE, M_NOWAIT | M_ZERO);
		assert(p);
		for (size_t i = 0; i < size; i++)
			assert(!p[i]);
		assert(free(p, M_PIPE));
	}
	kheap_trim();
}

static struct sleep_channel event;
static unsigned started, resumed;

static void
sleeper(void *arg)
{
	assert(thread_can_sleep());
	uint64_t before = thread_sleep_snapshot(&event);
	if (!started) {
		assert(!thread_wakeup(&event));
		assert(thread_sleep(&event, before));
	}
	started++;
	assert(thread_sleep(&event, thread_sleep_snapshot(&event)));
	assert(++resumed == (uintptr_t)arg);
}

// Race a separate host thread against the AP switching out. All context
// switches still happen on the AP, including a wake before the stack save.
enum { ROUNDS = 10000 };
static unsigned requested, sent;
static bool race_done;

static void *
notifier(void *arg)
{
	(void)arg;
	for (unsigned i = 1; i <= ROUNDS; i++) {
		while (__atomic_load_n(&requested, __ATOMIC_ACQUIRE) != i)
			__asm__ volatile ("pause");
		assert(thread_wakeup_one(&event) <= 1);
		__atomic_store_n(&sent, i, __ATOMIC_RELEASE);
	}
	return NULL;
}

static void
racer(void *arg)
{
	(void)arg;
	for (unsigned i = 1; i <= ROUNDS; i++) {
		uint64_t seq = thread_sleep_snapshot(&event);
		__atomic_store_n(&requested, i, __ATOMIC_RELEASE);
		assert(thread_sleep(&event, seq));
		while (__atomic_load_n(&sent, __ATOMIC_ACQUIRE) != i)
			__asm__ volatile ("pause");
	}
	race_done = true;
}

static bool allocated;
static void
waiter(void *arg)
{
	(void)arg;
	assert(!malloc(SIZE_MAX, M_TEMP, M_WAITOK));
	assert(!malloc(0, M_TEMP, M_WAITOK));
	assert(!malloc(2 * P, M_SOCKET, M_NOWAIT));
	unsigned char *p = malloc(2 * P, M_SOCKET, M_WAITOK | M_ZERO);
	assert(p);
	for (unsigned i = 0; i < 2 * P; i++)
		assert(!p[i]);
	assert(free(p, M_SOCKET));
	allocated = true;
}

static unsigned stage;

static void
urgent(void *arg)
{
	(void)arg;
	assert(stage == 3);
	stage++;
}

static void
timed_worker(void *arg)
{
	(void)arg;
	assert(stage == 0);
	for (unsigned i = 1; i < THREAD_QUANTUM_TICKS; i++) {
		scheduler_tick();
		assert(stage == 0);
	}
	stage = 1;
	scheduler_tick();
	assert(stage == 2);
	assert(thread_create_prio(0, urgent, NULL, THREAD_PRIO_HIGH));
	stage = 3;
	scheduler_tick();
	assert(stage == 4);
	thread_preempt_disable();
	thread_preempt_disable();
	assert(!thread_can_sleep());
	for (unsigned i = 0; i <= THREAD_QUANTUM_TICKS; i++)
		scheduler_tick();
	thread_preempt_enable();
	assert(stage == 4 && !thread_can_sleep() && !scheduler_can_yield());
	stage = 5;
	thread_preempt_enable();
	assert(stage == 6 && thread_can_sleep() && scheduler_can_yield());
	stage = 7;
}

static void
deferred_high(void *arg)
{
	(void)arg;
	thread_preempt_disable();
	for (unsigned i = 0; i < THREAD_QUANTUM_TICKS; i++)
		scheduler_tick();
	thread_preempt_enable();
	// A timer decision can renew this worker. A voluntary yield would
	// unconditionally return to the lower priority bootstrap thread.
	stage = 8;
}

static void
slices(void)
{
	assert(thread_create_on_cpu(0, timed_worker, NULL));
	scheduler_tick();
	assert(!stage);
	thread_yield();
	assert(stage == 1);
	stage = 2;
	thread_yield();
	assert(stage == 4);
	thread_yield();
	assert(stage == 5);
	stage = 6;
	thread_yield();
	assert(stage == 7);
	uint64_t kernel, user, before, previous;
	scheduler_switch_totals(&before, &previous);
	assert(thread_create_prio(0, deferred_high, NULL, THREAD_PRIO_HIGH));
	thread_yield();
	assert(stage == 8);
	scheduler_user_dispatch(1);
	scheduler_user_dispatch(1);
	scheduler_user_dispatch(2);
	scheduler_switch_totals(&kernel, &user);
	assert(kernel == before + 2 && user == previous + 1);
	thread_yield();
	assert(!scheduler_has_work());
	puts("scheduler: quantum, priority and deferred preemption passed");
}

static unsigned dispatch_order[12], dispatched;

static void
record_priority(void *arg)
{
	assert(dispatched < 12);
	dispatch_order[dispatched++] = (uintptr_t)arg;
}

static void
priorities(void)
{
	assert(!thread_create_prio(0, record_priority, NULL, THREAD_PRIO_COUNT));
	assert(thread_create_prio(0, record_priority, (void *)11, THREAD_PRIO_LOW));
	assert(thread_create_on_cpu(0, record_priority, (void *)10));
	for (uintptr_t id = 0; id < 10; id++)
		assert(thread_create_prio(0, record_priority, (void *)id, THREAD_PRIO_HIGH));
	while (scheduler_has_work())
		thread_yield();
	assert(dispatched == 12);
	for (unsigned i = 0; i < 8; i++)
		assert(dispatch_order[i] == i);
	assert(dispatch_order[8] == 11 && dispatch_order[9] == 10);
	assert(dispatch_order[10] == 8 && dispatch_order[11] == 9);
}

void test_sync(void);
void sync_peer(void *arg);
void sync_verify(void);
static bool finished[2];

static void
run_peer(void *arg)
{
	sync_peer(arg);
	finished[(uintptr_t)arg] = true;
}

static void *
drive_ap(void *arg)
{
	(void)arg;
	secondary = true;
	while (!finished[1] || scheduler_has_work())
		scheduler_idle();
	return NULL;
}

static unsigned balance_steps;

static void
check_cpu(void *arg)
{
	assert(smp_current_cpu()->logical_id == (uintptr_t)arg);
	balance_steps++;
}

static void
mobile_worker(void *arg)
{
	struct mtx *lock = arg;
	struct thread *self = thread_current();
	volatile unsigned cookie = 12345;
	assert(secondary && mtx_lock(lock));
	thread_yield();
	assert(secondary && mtx_unlock(lock));
	thread_yield();
	assert(!secondary && thread_current() == self && cookie == 12345);
	balance_steps++;
}

static void
balance(void)
{
	struct mtx lock = MTX_NAMED("test.balance");
	assert(thread_create_unbound(mobile_worker, &lock, THREAD_PRIO_NORMAL));
	assert(scheduler_worker_load(&ap) == 1 && !scheduler_worker_load(&cpu));
	assert(thread_create_unbound(check_cpu, NULL, THREAD_PRIO_NORMAL));
	assert(scheduler_worker_total() == 2);
	thread_yield();
	thread_yield();
	assert(balance_steps == 1 && !scheduler_has_work());
	secondary = true;
	scheduler_idle();
	secondary = false;
	assert(thread_create_prio(1, check_cpu, (void *)1, THREAD_PRIO_LOW));
	assert(!scheduler_has_work()); // The only movable worker owns a mutex.
	secondary = true;
	scheduler_idle();
	secondary = false;
	assert(scheduler_has_work());
	thread_yield();
	thread_yield();
	assert(balance_steps == 2 && !scheduler_has_work());
	secondary = true;
	scheduler_idle();
	scheduler_idle();
	assert(balance_steps == 3 && !scheduler_has_work());
	assert(!scheduler_worker_load(&ap) && !scheduler_worker_load(&cpu));
	assert(scheduler_worker_total() == 0);
	secondary = false;
	puts("scheduler: balanced placement, lock pinning and stack migration passed");
}

static void
scheduling(void)
{
	cpu.bsp = true;
	cpu.state = ap.state = SMP_CPU_ONLINE;
	ap.logical_id = 1;
	assert(scheduler_init() && scheduler_start_secondary_cpus());
	assert(!thread_can_sleep() && !thread_sleep(&event, 0));
	priorities();
	slices();
	test_sync();
	kheap_trim();
	assert(!pages);
	// The first four read owners fit in the thread. An overflow record
	// can fail without changing the new lock or any earlier ownership.
	struct rwlock nested[5] = {0};
	budget = 0;
	for (unsigned i = 0; i < 4; i++)
		assert(rw_try_rlock(&nested[i]));
	assert(!rw_try_rlock(&nested[4]) && !rw_rowned(&nested[4]));
	assert(rw_try_wlock(&nested[4]) && rw_wunlock(&nested[4]));
	budget = PAGES;
	assert(rw_try_rlock(&nested[4]));
	for (unsigned i = 0; i < 5; i++)
		assert(rw_rowned(&nested[i]) && rw_runlock(&nested[i]));
	for (uintptr_t i = 1; i <= 3; i++)
		assert(thread_create_on_cpu(0, sleeper, (void *)i));
	thread_yield();
	assert(started == 3 && !resumed && !scheduler_has_work());
	assert(thread_wakeup_one(&event) == 1);
	thread_yield();
	assert(resumed == 1 && thread_wakeup(&event) == 2);
	thread_yield();
	thread_yield();
	assert(resumed == 3 && !scheduler_has_work());
	assert(thread_create_on_cpu(1, sleeper, (void *)4) && kicks == 1);
	secondary = true;
	scheduler_idle();
	assert(!scheduler_has_work() && started == 4);
	secondary = false;
	assert(thread_wakeup(&event) == 1 && kicks == 2);
	secondary = true;
	scheduler_idle();
	scheduler_idle();
	assert(resumed == 4 && !scheduler_has_work());
	secondary = false;
	assert(thread_create_on_cpu(1, racer, NULL));
	pthread_t sender;
	assert(!pthread_create(&sender, NULL, notifier, NULL));
	secondary = true;
	while (!race_done)
		scheduler_idle();
	scheduler_idle();
	assert(!pthread_join(sender, NULL));
	assert(!scheduler_has_work() && !thread_wakeup(&event));
	secondary = false;
	assert(thread_create_on_cpu(0, run_peer, NULL));
	assert(thread_create_on_cpu(1, run_peer, (void *)1));
	assert(!pthread_create(&sender, NULL, drive_ap, NULL));
	while (!finished[0] || scheduler_has_work())
		thread_yield();
	assert(!pthread_join(sender, NULL));
	sync_verify();
	kheap_trim();
	assert(!pages && thread_create_on_cpu(0, waiter, NULL));
	void *pin = malloc(2 * P, M_PIPE, M_NOWAIT);
	assert(pin);
	budget = pages;
	thread_yield();
	assert(!allocated && !scheduler_has_work());
	assert(!free(pin, M_THREAD) && !scheduler_has_work());
	assert(free(pin, M_PIPE) && scheduler_has_work());
	thread_yield();
	assert(allocated);
	thread_yield();
	budget = PAGES;
	kheap_trim();
	assert(!pages);
	allocated = false;
	assert(thread_create_on_cpu(0, waiter, NULL));
	uint64_t frame;
	assert(pmm_alloc_page(&frame));
	budget = pages + 1;
	thread_yield();
	assert(!allocated && !scheduler_has_work());
	assert(pmm_free_page(frame) && scheduler_has_work());
	thread_yield();
	assert(allocated);
	thread_yield();
	budget = PAGES;
	kheap_trim();
	assert(!pages);
	// A partial mapping failure returns frames through the PMM too.
	// Those notifications must not spin the allocating thread.
	allocated = false;
	assert(thread_create_on_cpu(0, waiter, NULL));
	assert(pmm_alloc_page(&frame));
	unsigned before = pages;
	fail_map = 1;
	thread_yield();
	assert(!allocated && !scheduler_has_work() && pages == before);
	fail_map = -1;
	assert(pmm_free_page(frame) && scheduler_has_work());
	thread_yield();
	assert(allocated);
	thread_yield();
	kheap_trim();
	assert(!pages);
	balance();
	kheap_trim();
	assert(!pages);
	puts("scheduler: early wake, FIFO, broadcast, remote dispatch and M_WAITOK passed");
}

static void
guards(void)
{
	// These sizes end exactly at the slot guard and arena footer.
	const size_t sizes[] = {24, 2056};
	for (unsigned i = 0; i < 2; i++) {
		unsigned char *p = kheap_alloc(sizes[i]);
		assert(p && !kheap_free(p + 16));
		p[sizes[i]] ^= 1;
		assert(!kheap_free(p));
		p[sizes[i]] ^= 1;
		assert(kheap_free(p));
		assert(kheap_trim() == 1 && !pages);
		assert(!kheap_free(p));
	}
}

static void
pool_overflow(void)
{
	// The simulated heap gives one CPU 256 pages with three slots each.
	enum { COUNT = 850 };
	unsigned char *objects[COUNT];
	for (unsigned i = 0; i < COUNT; i++) {
		objects[i] = kheap_alloc(1024);
		assert(objects[i]);
		memset(objects[i], i, 1024);
	}
	struct kheap_stats s;
	kheap_get_stats(&s);
	assert(s.live_objects == COUNT && s.arena_pages && s.pool_pages);
	// Walk all objects in a different order, crossing the arena boundary.
	for (unsigned n = 0; n < COUNT; n++) {
		unsigned i = n * 79 % COUNT;
		for (unsigned j = 0; j < 1024; j++)
			assert(objects[i][j] == (unsigned char)i);
		assert(kheap_free(objects[i]));
	}
	kheap_trim();
	assert(!pages);
}

static void
statistics(void)
{
	struct kheap_stats s;
	void *a = kheap_alloc(2000), *b = kheap_alloc(2000), *c = kheap_alloc(2000);
	void *d = kheap_alloc(32);
	assert(a && b && c && d && kheap_free(b));
	kheap_get_stats(&s);
	assert(s.live_objects == 3 && s.arena_pages + s.pool_pages == pages);
	assert(s.pool_pages == 1 && !s.spare_pages && s.largest_free_block > 0);
	assert(s.largest_free_block < s.arena_free_bytes);
	assert(kheap_free(a) && kheap_free(c) && kheap_free(d));
	kheap_get_stats(&s);
	assert(!s.live_objects && s.spare_pages == 1);
	for (unsigned t = 0; t < M_TYPE_COUNT; t++)
		assert(!s.usage[t].objects && !s.usage[t].bytes);
	assert(s.largest_free_block == s.arena_free_bytes && s.arena_free_bytes == s.arena_pages * P);
	kheap_trim();
	kheap_get_stats(&s);
	assert(!s.arena_pages && !s.pool_pages && !s.arena_free_bytes);
}

static void
parallel(void)
{
	pthread_t threads[WORKERS];
	assert(!pthread_barrier_init(&phase, NULL, WORKERS));
	for (uintptr_t i = 0; i < WORKERS; i++)
		assert(!pthread_create(&threads[i], NULL, worker, (void *)i));
	for (unsigned i = 0; i < WORKERS; i++)
		assert(!pthread_join(threads[i], NULL));
	assert(!pthread_barrier_destroy(&phase));
	kheap_trim();
	assert(!pages);
	for (unsigned i = 0; i < PAGES; i++)
		assert(!busy[i] && !mapping[i]);
	puts("heap: cross-CPU frees, concurrent trimming and payloads passed");
}

int
main(int argc, char **argv)
{
	arena = mmap(NULL, PAGES * P, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	assert(arena != MAP_FAILED && !kheap_alloc(1));
	assert(kheap_init() && !kheap_init());
	if (argc == 2 && !strcmp(argv[1], "--bench"))
		bench();
	else {
		basic();
		typed();
		guards();
		pool_overflow();
		statistics();
		parallel();
		scheduling();
	}
	return 0;
}
