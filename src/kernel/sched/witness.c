// Optional lock-order checker for kernel locks. No allocation
// or sleeping is permitted while a queue guard is held.
#define WITNESS_INTERNAL
#include "kernel/witness.h"
#include "abi/sysctl.h"
#include "kernel/smp.h"
#include "kernel/timer.h"
#include "kernel/log.h"
#include "thread.h"

#define LIMIT WITNESS_CAPACITY
#define BIT(n) (UINT64_C(1) << ((n) % 64))

struct node {
	uint64_t edges[WITNESS_WORDS];
	uint64_t reachable[WITNESS_WORDS];
	struct os_witness_lock stats;
	uint64_t exclusive_start;
	uint64_t contended, releases;
	uint64_t wait_ns, max_wait_ns, hold_ns, max_hold_ns;
};

struct lock_graph {
	struct node nodes[LIMIT];
	unsigned count;
	bool exhausted;
	uint64_t reversals;
};

static struct lock_graph sleep_graph, spin_graph;
#ifdef KERNEL_SPINLOCK_HOST_TEST
static _Thread_local uint64_t host_held[WITNESS_WORDS];
#else
static uint64_t cpu_held[SMP_MAX_CPUS][WITNESS_WORDS];
#endif
static struct spinlock graph = SPINLOCK_INITIALIZER;
unsigned lock_tracking;

void
witness_enable(void)
{
	__atomic_fetch_or(&lock_tracking, LOCK_TRACK_ORDER, __ATOMIC_RELEASE);
}

void
lockprof_enable(void)
{
	__atomic_fetch_or(&lock_tracking, LOCK_TRACK_TIME, __ATOMIC_RELEASE);
}

uint64_t
witness_reversals(void)
{
	return __atomic_load_n(&sleep_graph.reversals, __ATOMIC_RELAXED);
}

static bool
contains(const uint64_t *set, unsigned n)
{
	return (set[n / 64] & BIT(n)) != 0;
}

// IDs are never recycled. A new lock at an old address starts fresh.
static void
register_lock(struct lock_graph *g, unsigned *id, const char *name, unsigned type)
{
	char *dest = g->nodes[g->count].stats.name;
	unsigned n = 0;
	while (name[n] && n < sizeof(g->nodes[0].stats.name) - 5) {
		dest[n] = name[n];
		n++;
	}
	g->nodes[g->count].stats.kind = type;
	*id = ++g->count;
	g->nodes[*id - 1].stats.id = *id;
	dest[n++] = '#';
	dest[n++] = '0' + g->count / 100;
	dest[n++] = '0' + g->count / 10 % 10;
	dest[n] = '0' + g->count % 10;
}

// Before adding from -> to, every predecessor of from already knows
// about from. Each such row gains to and all of its descendants.
static void
learn(struct lock_graph *g, unsigned from, unsigned to)
{
	if (contains(g->nodes[from].reachable, to))
		return;
	g->nodes[from].edges[to / 64] |= BIT(to);
	for (unsigned i = 0; i < g->count; i++) {
		uint64_t *row = g->nodes[i].reachable;
		if (i != from && !contains(row, from))
			continue;
		row[to / 64] |= BIT(to);
		for (unsigned w = 0; w < WITNESS_WORDS; w++)
			row[w] |= g->nodes[to].reachable[w];
	}
}

static char *
append(char *out, const char *text)
{
	while (*text)
		*out++ = *text++;
	return out;
}

static void
report(struct lock_graph *g, unsigned held, unsigned wanted, uint64_t flags)
{
	// At most eleven names of 31 bytes plus separators and the prefix.
	char message[512];
	g->nodes[wanted].stats.violations++;
	__atomic_add_fetch(&g->reversals, 1, __ATOMIC_RELAXED);
	char *out = append(message, held == wanted ?
	    "WITNESS: recursive acquisition, rejected " :
	    "WITNESS: lock order reversal, rejected ");
	out = append(out, g->nodes[held].stats.name);
	out = append(out, " -> ");
	out = append(out, g->nodes[wanted].stats.name);
	out = append(out, ", learned path ");
	unsigned at = wanted;
	for (unsigned depth = 0; at != held && depth < 8; depth++) {
		out = append(out, g->nodes[at].stats.name);
		out = append(out, " -> ");
		for (unsigned i = 0; i < g->count; i++) {
			if (contains(g->nodes[at].edges, i) &&
			    (i == held || contains(g->nodes[i].reachable, held))) {
				at = i;
				break;
			}
		}
	}
	if (at != held)
		out = append(out, "... -> ");
	out = append(out, g->nodes[held].stats.name);
	*out++ = '\n';
	*out = 0;
	spinlock_unlock_irqrestore(&graph, flags);
	klog(message);
}

static bool
enter(struct lock_graph *g, uint64_t *held_set, unsigned *id,
    const char *kind, unsigned type, bool blocking)
{
	uint64_t flags = spinlock_lock_irqsave(&graph);
	if (*id == UINT32_MAX && g == &spin_graph) {
		spinlock_unlock_irqrestore(&graph, flags);
		return true;
	}
	if (!*id && g->count == LIMIT) {
		bool warn = !g->exhausted;
		g->exhausted = true;
		spinlock_unlock_irqrestore(&graph, flags);
		if (warn)
			klog(g == &spin_graph ?
			    "WITNESS: spin graph full, new spinlocks untracked\n" :
			    "WITNESS: sleep graph full, new mutexes and rwlocks untracked\n");
		return true;
	}
	if (!*id)
		register_lock(g, id, kind, type);
	unsigned to = *id - 1;
	if (to >= g->count) {
		spinlock_unlock_irqrestore(&graph, flags);
		klog("WITNESS: uninitialized lock ID\n");
		return false;
	}
	if (witness_enabled() && contains(held_set, to)) {
		report(g, to, to, flags);
		return false;
	}
	if (blocking && witness_enabled()) {
		// Check the entire held set before publishing any edge.
		for (unsigned w = 0; w < WITNESS_WORDS; w++) {
			uint64_t conflict = held_set[w] & g->nodes[to].reachable[w];
			if (conflict) {
				unsigned held = w * 64 + __builtin_ctzll(conflict);
				report(g, held, to, flags);
				return false;
			}
		}
		for (unsigned w = 0; w < WITNESS_WORDS; w++) {
			uint64_t bits = held_set[w];
			while (bits) {
				learn(g, w * 64 + __builtin_ctzll(bits), to);
				bits &= bits - 1;
			}
		}
	}
	g->nodes[to].stats.waiting++;
	held_set[to / 64] |= BIT(to);
	spinlock_unlock_irqrestore(&graph, flags);
	return true;
}

bool
witness_enter(struct thread *self, struct witness_lock *lock,
    bool rw, bool blocking)
{
	if (!lock_tracking_enabled())
		return true;
	return enter(&sleep_graph, self->witness_held, &lock->id,
	    lock->name ? lock->name : (rw ? "rw" : "mtx"),
	    rw ? OS_WITNESS_RW : OS_WITNESS_MTX, blocking);
}

static void
accumulate(uint64_t *total, uint64_t *maximum, uint64_t start, uint64_t end)
{
	uint64_t delta = end >= start ? end - start : 0;
	if (delta > *maximum)
		*maximum = delta;
	*total = delta > UINT64_MAX - *total ? UINT64_MAX : *total + delta;
}

uint64_t
lockprof_wait_start(void)
{
	return lockprof_enabled() ? timer_monotonic_ns() : LOCK_NO_WAIT;
}

static void
record_release(struct node *node, uint64_t start, uint64_t end)
{
	node->releases++;
	accumulate(&node->hold_ns, &node->max_hold_ns, start, end);
}

static void
remove_hold(struct thread *self, const struct witness_lock *lock, bool cancel, uint64_t start)
{
	if (lock_tracking_enabled() && lock->id) {
		unsigned id = lock->id - 1;
		uint64_t end = lockprof_wait_start();
		uint64_t flags = spinlock_lock_irqsave(&graph);
		if (cancel)
			sleep_graph.nodes[id].stats.waiting--;
		else {
			struct node *node = &sleep_graph.nodes[id];
			node->stats.holders--;
			// A shared reader keeps its own start in the thread's hold
			// record. Exclusive owners can use the single node timestamp.
			if (end != LOCK_NO_WAIT)
				record_release(node, start == LOCK_NO_WAIT ?
				    node->exclusive_start : start, end);
		}
		self->witness_held[id / 64] &= ~BIT(id);
		spinlock_unlock_irqrestore(&graph, flags);
	}
}

void
witness_cancel(struct thread *self, const struct witness_lock *lock)
{
	remove_hold(self, lock, true, LOCK_NO_WAIT);
}

void
witness_leave(struct thread *self, const struct witness_lock *lock, uint64_t start)
{
	remove_hold(self, lock, false, start);
}

// IRQs are masked across the entire spin interval. Scheduler switches may
// publish a new current thread before the CPU queue lock is released.
static uint64_t *
local_spins(void)
{
#ifdef KERNEL_SPINLOCK_HOST_TEST
	return host_held;
#else
	struct smp_cpu *cpu = smp_current_cpu();
	return cpu_held[cpu ? cpu->logical_id : 0];
#endif
}

bool
witness_spin_enter(unsigned *id, const char *name)
{
	return enter(&spin_graph, local_spins(), id, name ? name : "spin", OS_WITNESS_SPIN, true);
}

void
witness_spin_leave(unsigned id)
{
	if (id && id <= LIMIT) {
		uint64_t end = lockprof_wait_start();
		uint64_t flags = spinlock_lock_irqsave(&graph);
		struct node *node = &spin_graph.nodes[id - 1];
		node->stats.holders--;
		if (end != LOCK_NO_WAIT)
			record_release(node, node->exclusive_start, end);
		local_spins()[(id - 1) / 64] &= ~BIT(id - 1);
		spinlock_unlock_irqrestore(&graph, flags);
	}
}

uint64_t
witness_acquired(unsigned id, bool spin, uint64_t wait_start)
{
	if (!id || id > LIMIT)
		return LOCK_NO_WAIT;
	uint64_t now = lockprof_wait_start();
	struct lock_graph *g = spin ? &spin_graph : &sleep_graph;
	uint64_t flags = spinlock_lock_irqsave(&graph);
	struct node *node = &g->nodes[id - 1];
	node->stats.waiting--;
	node->stats.holders++;
	node->stats.acquisitions++;
	if (now != LOCK_NO_WAIT) {
		node->exclusive_start = now;
		if (wait_start != LOCK_NO_WAIT) {
			node->contended++;
			accumulate(&node->wait_ns, &node->max_wait_ns, wait_start, now);
		}
	}
	spinlock_unlock_irqrestore(&graph, flags);
	return now;
}

static struct os_witness_graph
summary(const struct lock_graph *g)
{
	return (struct os_witness_graph){
		.count = g->count, .exhausted = g->exhausted,
		.violations = __atomic_load_n(&g->reversals, __ATOMIC_RELAXED)
	};
}

// The optional destination has room for both full graphs. Never allocate
// or copy to user memory while holding the diagnostic lock.
size_t
witness_snapshot(struct os_witness_info *info, struct os_witness_lock *rows)
{
	uint64_t flags = spinlock_lock_irqsave(&graph);
	*info = (struct os_witness_info){
		.version = OS_WITNESS_VERSION, .enabled = witness_enabled(),
		.capacity = LIMIT, .record_size = sizeof(*rows),
	};
	if (info->enabled) {
		info->sleep = summary(&sleep_graph);
		info->spin = summary(&spin_graph);
	}
	size_t n = 0;
	if (rows && info->enabled) {
		for (unsigned i = 0; i < sleep_graph.count; i++)
			rows[n++] = sleep_graph.nodes[i].stats;
		for (unsigned i = 0; i < spin_graph.count; i++)
			rows[n++] = spin_graph.nodes[i].stats;
	}
	spinlock_unlock_irqrestore(&graph, flags);
	return sizeof(*info) + n * sizeof(*rows);
}

static void
profile_record(struct os_lockprof_record *row, const struct node *node)
{
	for (unsigned i = 0; i < sizeof(row->name); i++)
		row->name[i] = node->stats.name[i];
	row->id = node->stats.id;
	row->kind = node->stats.kind;
	row->acquisitions = node->stats.acquisitions;
	row->contended = node->contended;
	row->releases = node->releases;
	row->wait_ns = node->wait_ns;
	row->max_wait_ns = node->max_wait_ns;
	row->hold_ns = node->hold_ns;
	row->max_hold_ns = node->max_hold_ns;
}

// A caller supplying rows reserves space for both full graphs.
size_t
lockprof_snapshot(struct os_lockprof_info *info, struct os_lockprof_record *rows)
{
	*info = (struct os_lockprof_info){
		.version = OS_LOCKPROF_VERSION, .enabled = lockprof_enabled(),
		.capacity = 2 * LIMIT, .record_size = sizeof(*rows),
		.tick_fallback = timer_tsc_frequency() == 0
	};
	if (!info->enabled)
		return sizeof(*info);
	uint64_t flags = spinlock_lock_irqsave(&graph);
	info->exhausted = sleep_graph.exhausted || spin_graph.exhausted;
	if (rows) {
		for (unsigned i = 0; i < sleep_graph.count; i++)
			profile_record(&rows[info->count++], &sleep_graph.nodes[i]);
		for (unsigned i = 0; i < spin_graph.count; i++)
			profile_record(&rows[info->count++], &spin_graph.nodes[i]);
	}
	spinlock_unlock_irqrestore(&graph, flags);
	return sizeof(*info) + info->count * sizeof(*rows);
}
