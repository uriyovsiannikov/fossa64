#include <assert.h>
#include <stdio.h>
#include <pthread.h>
#include "kernel/sync.h"
#include "abi/sysctl.h"

static struct mtx mutex = MTX_INITIALIZER;
static unsigned order;

static void
contender(void *arg)
{
	assert(!mtx_owned(&mutex) && !mtx_unlock(&mutex));
	assert(!mtx_trylock(&mutex));
	assert(mtx_lock(&mutex) && mtx_owned(&mutex));
	assert(!mtx_lock(&mutex) && !mtx_trylock(&mutex));
	assert(++order == (uintptr_t)arg);
	assert(mtx_unlock(&mutex) && !mtx_owned(&mutex));
}

// The bootstrap thread drives cooperative workers until all stacks are reaped.
static void
drain(void)
{
	for (unsigned n = 0; scheduler_has_work(); n++) {
		assert(n < 100);
		thread_yield();
	}
}

static struct cv available = CV_INITIALIZER;
static unsigned tokens, done;

static void
consumer(void *arg)
{
	assert(!cv_wait(&available, &mutex));
	assert(mtx_lock(&mutex));
	while (!tokens) {
		assert(cv_wait(&available, &mutex));
		assert(mtx_owned(&mutex));
	}
	tokens--;
	assert(++done == (uintptr_t)arg);
	assert(mtx_unlock(&mutex));
}

static void
wrong_mutex(void *arg)
{
	(void)arg;
	struct mtx other;
	mtx_init(&other);
	assert(mtx_lock(&other));
	assert(!cv_wait(&available, &other));
	assert(mtx_owned(&other) && mtx_unlock(&other));
}

static void
conditions(void)
{
	assert(!cv_signal(&available) && !cv_broadcast(&available));
	for (uintptr_t n = 1; n <= 3; n++)
		assert(thread_create_on_cpu(0, consumer, (void *)n));
	assert(thread_create_on_cpu(0, wrong_mutex, NULL));
	drain();
	assert(!done && mtx_trylock(&mutex));
	assert(!cv_wait(&available, &mutex) && mtx_owned(&mutex));
	tokens = 1;
	assert(cv_signal(&available));
	drain();
	assert(!done && mtx_unlock(&mutex));
	drain();
	assert(done == 1 && !tokens);
	assert(mtx_trylock(&mutex));
	tokens = 2;
	assert(cv_broadcast(&available) == 2 && mtx_unlock(&mutex));
	drain();
	assert(done == 3 && !tokens);
	puts("sync: signal, broadcast and mutex reacquisition passed");
}

static struct rwlock rw = RW_INITIALIZER;
static unsigned phase, readers;

static void
reader(void *arg)
{
	unsigned expected = (uintptr_t)arg;
	assert(!rw_runlock(&rw) && !rw_wunlock(&rw));
	assert(rw_rlock(&rw) && rw_rowned(&rw));
	assert(!rw_rlock(&rw) && !rw_wlock(&rw) && !rw_wowned(&rw));
	assert(phase == expected);
	readers++;
	thread_yield();
	assert(phase == expected && readers == 2);
	assert(rw_runlock(&rw) && !rw_runlock(&rw));
}

static void
writer(void *arg)
{
	unsigned expected = (uintptr_t)arg;
	assert(!rw_try_wlock(&rw) && !rw_runlock(&rw));
	assert(rw_wlock(&rw) && rw_wowned(&rw));
	assert(!rw_wlock(&rw) && !rw_rlock(&rw) && !rw_runlock(&rw));
	assert(readers == 2 && phase == expected);
	readers = 0;
	phase++;
	assert(rw_wunlock(&rw) && !rw_wunlock(&rw));
}

static void
reader_writer(void)
{
	assert(rw_try_rlock(&rw));
	for (uintptr_t n = 0; n < 2; n++) {
		assert(thread_create_on_cpu(0, reader, (void *)n));
		assert(thread_create_on_cpu(0, reader, (void *)n));
		assert(thread_create_on_cpu(0, writer, (void *)n));
	}
	thread_yield();
	assert(readers == 2 && !phase && rw_runlock(&rw));
	assert(!rw_try_rlock(&rw));
	drain();
	assert(phase == 2 && !readers && rw_try_wlock(&rw));
	assert(!rw_try_rlock(&rw) && rw_wunlock(&rw));
	struct rwlock nested[10];
	for (unsigned n = 0; n < 10; n++) {
		rw_init(&nested[n]);
		assert(rw_try_rlock(&nested[n]));
	}
	for (unsigned n = 0; n < 10; n++)
		assert(rw_runlock(&nested[(n * 7) % 10]));
	puts("sync: shared reader batches, ordered writers and nested ownership passed");
}

static struct mtx first;
static unsigned step;

static void
low_owner(void *arg)
{
	(void)arg;
	assert(thread_priority_current() == THREAD_PRIO_LOW);
	assert(mtx_lock(&first));
	step = 1;
	thread_yield();
	assert(step == 2 && thread_priority_current() == THREAD_PRIO_HIGH);
	step++;
	assert(mtx_unlock(&first));
	assert(thread_priority_current() == THREAD_PRIO_LOW);
}

static void
high_waiter(void *arg)
{
	(void)arg;
	assert(step == 1 && !mtx_trylock(&first));
	step++;
	assert(mtx_lock(&first));
	assert(step == 3 && thread_priority_current() == THREAD_PRIO_HIGH);
	assert(mtx_unlock(&first));
	step++;
}

static void
medium_work(void *arg)
{
	(void)arg;
	assert(step == 4 && thread_priority_current() == THREAD_PRIO_NORMAL);
	step++;
}

static void
inversion(void)
{
	assert(thread_create_prio(0, low_owner, NULL, THREAD_PRIO_LOW));
	thread_yield();
	assert(step == 1);
	assert(thread_create_on_cpu(0, medium_work, NULL));
	assert(thread_create_prio(0, high_waiter, NULL, THREAD_PRIO_HIGH));
	drain();
	assert(step == 5);
	puts("sync: inherited owner ran before unrelated normal work");
}

static struct mtx second;
static unsigned chain;

static void
chain_end(void *arg)
{
	(void)arg;
	assert(mtx_lock(&first));
	chain = 1;
	thread_yield();
	assert(chain == 3 && thread_priority_current() == THREAD_PRIO_HIGH);
	// The middle thread holds second and already waits on first.
	assert(!mtx_lock(&second) && mtx_owned(&first));
	chain++;
	assert(mtx_unlock(&first));
	assert(thread_priority_current() == THREAD_PRIO_LOW);
}

static void
chain_head(void *arg)
{
	(void)arg;
	assert(chain == 2);
	chain++;
	assert(mtx_lock(&second) && chain == 5);
	assert(mtx_unlock(&second));
	chain++;
}

static void
chain_middle(void *arg)
{
	(void)arg;
	assert(chain == 1 && mtx_lock(&second));
	chain++;
	assert(thread_create_prio(0, chain_head, NULL, THREAD_PRIO_HIGH));
	assert(mtx_lock(&first) && chain == 4);
	assert(thread_priority_current() == THREAD_PRIO_HIGH);
	assert(mtx_unlock(&first) && thread_priority_current() == THREAD_PRIO_HIGH);
	chain++;
	assert(mtx_unlock(&second) && thread_priority_current() == THREAD_PRIO_NORMAL);
}

static void
transitive(void)
{
	assert(thread_create_prio(0, chain_end, NULL, THREAD_PRIO_LOW));
	thread_yield();
	assert(thread_create_on_cpu(0, chain_middle, NULL));
	drain();
	assert(chain == 6);
	puts("sync: transitive donation, cycle rejection and restoration passed");
}

static unsigned acquired;

static void
multiple_owner(void *arg)
{
	(void)arg;
	assert(mtx_lock(&first) && mtx_lock(&second));
	thread_yield();
	assert(thread_priority_current() == THREAD_PRIO_HIGH);
	assert(mtx_unlock(&first));
	assert(thread_priority_current() == THREAD_PRIO_NORMAL);
	assert(mtx_unlock(&second));
	assert(thread_priority_current() == THREAD_PRIO_LOW);
}

static void
take_mutex(void *arg)
{
	struct mtx *m = arg;
	assert(mtx_lock(m));
	if (thread_priority_current() == THREAD_PRIO_HIGH) {
		assert(!acquired && m == &first);
	} else {
		assert(acquired && thread_priority_current() == THREAD_PRIO_NORMAL);
	}
	acquired++;
	assert(mtx_unlock(m));
}

static void
multiple(void)
{
	assert(thread_create_prio(0, multiple_owner, NULL, THREAD_PRIO_LOW));
	thread_yield();
	assert(thread_create_on_cpu(0, take_mutex, &first));
	assert(thread_create_on_cpu(0, take_mutex, &second));
	thread_yield();
	assert(!acquired);
	assert(thread_create_prio(0, take_mutex, &first, THREAD_PRIO_HIGH));
	drain();
	assert(acquired == 3);
	puts("sync: priority handoff and independent mutex donations passed");
}

static struct mtx a = MTX_NAMED("test.a"), c = MTX_NAMED("test.c");
static struct rwlock b = RW_NAMED("test.b");

static void
learn_ab(void *arg)
{
	(void)arg;
	assert(mtx_lock(&a) && rw_rlock(&b));
	assert(mtx_unlock(&a) && rw_runlock(&b));
}

static void
learn_bc(void *arg)
{
	(void)arg;
	assert(rw_wlock(&b) && mtx_lock(&c));
	assert(mtx_unlock(&c) && rw_wunlock(&b));
}

static void
reverse_order(void *arg)
{
	(void)arg;
	assert(mtx_lock(&c));
	assert(!mtx_lock(&a) && !mtx_owned(&a));
	assert(!rw_rlock(&b) && !rw_rowned(&b));
	assert(!rw_wlock(&b) && !rw_wowned(&b));
	assert(mtx_owned(&c) && mtx_unlock(&c));
	assert(mtx_lock(&a) && rw_rlock(&b) && mtx_lock(&c));
	assert(mtx_unlock(&c) && rw_runlock(&b) && mtx_unlock(&a));
}

static void
witness_lifetime(void *arg)
{
	(void)arg;
	struct mtx inner = MTX_NAMED("old"), outer = MTX_NAMED("outer");
	assert(mtx_lock(&inner) && mtx_trylock(&outer));
	assert(mtx_unlock(&outer) && mtx_unlock(&inner));
	// A nonblocking target imposes no order, but a successful trylock
	// is still a predecessor for subsequent blocking acquisitions.
	assert(mtx_trylock(&outer) && mtx_lock(&inner));
	assert(mtx_unlock(&inner) && mtx_unlock(&outer));
	assert(mtx_lock(&inner) && !mtx_lock(&outer) && mtx_unlock(&inner));
	mtx_init(&inner);
	assert(mtx_lock(&inner) && mtx_lock(&outer));
	assert(mtx_unlock(&outer) && mtx_unlock(&inner));

	// Cross every bitmap word and insert a bridge after its descendants.
	static struct mtx padding[192];
	for (unsigned n = 0; n < 192; n++)
		assert(mtx_lock(&padding[n]) && mtx_unlock(&padding[n]));
	assert(mtx_lock(&padding[75]) && mtx_lock(&padding[191]));
	assert(mtx_unlock(&padding[191]) && mtx_unlock(&padding[75]));
	assert(mtx_lock(&outer) && mtx_lock(&padding[75]));
	assert(mtx_unlock(&padding[75]) && mtx_unlock(&outer));
	assert(mtx_lock(&padding[191]) && !mtx_lock(&inner));
	assert(mtx_unlock(&padding[191]));
}

static void
snapshot_waiter(void *arg)
{
	struct mtx *m = arg;
	assert(mtx_lock(m) && mtx_unlock(m));
}

static void
snapshot_contention(void)
{
	static struct os_witness_lock rows[WITNESS_CAPACITY * 2];
	struct os_witness_info info;
	struct mtx m = MTX_NAMED("snapshot.mutex");
	assert(mtx_trylock(&m));
	assert(thread_create_on_cpu(0, snapshot_waiter, &m));
	drain();
	witness_snapshot(&info, rows);
	assert(m.witness.id && m.witness.id <= info.sleep.count);
	struct os_witness_lock *r = &rows[m.witness.id - 1];
	assert(r->kind == OS_WITNESS_MTX && r->holders == 1 && r->waiting == 1);
	assert(r->acquisitions == 1 && !r->violations);
	assert(mtx_unlock(&m));
	drain();
	witness_snapshot(&info, rows);
	assert(!r->holders && !r->waiting && r->acquisitions == 2);
}

static void
spin_checks(void)
{
	static struct os_witness_lock rows[WITNESS_CAPACITY * 2];
	struct os_witness_info info;
	struct spinlock left = SPINLOCK_INITIALIZER, right = SPINLOCK_INITIALIZER;
	uint64_t f = spinlock_lock_irqsave(&left);
	uint64_t g = spinlock_lock_irqsave(&right);
	spinlock_unlock_irqrestore(&right, g);
	spinlock_unlock_irqrestore(&left, f);
	g = spinlock_lock_irqsave(&right);
	assert(!spinlock_checked_irqsave(&left, &f, "left"));
	assert(!spinlock_checked_irqsave(&right, &f, "right"));
	assert(!left.held && right.held);
	size_t bytes = witness_snapshot(&info, rows);
	assert(info.enabled && info.spin.violations == 2 && !info.sleep.violations);
	assert(bytes == sizeof(info) + (info.spin.count + info.sleep.count) * sizeof(*rows));
	struct os_witness_lock *r = &rows[info.sleep.count + right.witness_id - 1];
	assert(r->kind == OS_WITNESS_SPIN && r->holders == 1 && !r->waiting);
	assert(r->acquisitions == 2 && r->violations == 1);
	spinlock_unlock_irqrestore(&right, g);
	witness_snapshot(&info, rows);
	assert(!r->holders && !r->waiting);
	puts("witness: spin reversal, recursion and snapshot accounting passed");
}

extern void advance_ns(uint64_t ns);
static struct mtx prof_mtx = MTX_NAMED("profile.mtx");
static struct rwlock prof_rw = RW_NAMED("profile.rw");

static void
profile_waiter(void *arg)
{
	(void)arg;
	assert(mtx_lock(&prof_mtx));
	advance_ns(7);
	assert(mtx_unlock(&prof_mtx));
}

static void
profile_reader(void *arg)
{
	(void)arg;
	assert(rw_rlock(&prof_rw));
	advance_ns(9);
	thread_yield();
	advance_ns(4);
	assert(rw_runlock(&prof_rw));
}

static void
profile_writer(void *arg)
{
	(void)arg;
	assert(rw_wlock(&prof_rw));
	advance_ns(6);
	assert(rw_wunlock(&prof_rw));
}

static const struct os_lockprof_record *
profile_row(unsigned id, unsigned kind)
{
	static struct os_lockprof_record rows[2 * WITNESS_CAPACITY];
	struct os_lockprof_info info;
	size_t bytes = lockprof_snapshot(&info, rows);
	assert(info.enabled && !info.exhausted && !info.tick_fallback);
	assert(bytes == sizeof(info) + info.count * sizeof(rows[0]));
	for (unsigned i = 0; i < info.count; i++)
		if (rows[i].id == id && rows[i].kind == kind)
			return &rows[i];
	assert(false);
	return NULL;
}

extern void signal_next_sample(unsigned *event);
static unsigned sampled;

static void *
contended_spin(void *arg)
{
	struct spinlock *spin = arg;
	signal_next_sample(&sampled);
	uint64_t flags = spinlock_lock_irqsave(spin);
	advance_ns(3);
	spinlock_unlock_irqrestore(spin, flags);
	return NULL;
}

static void
profile_checks(void)
{
	struct os_lockprof_info info;
	assert(lockprof_snapshot(&info, NULL) == sizeof(info) && !info.enabled);
	lockprof_enable();
	assert(!witness_enabled() && mtx_trylock(&prof_mtx));
	advance_ns(5);
	assert(thread_create_on_cpu(0, profile_waiter, NULL));
	drain();
	advance_ns(25);
	assert(mtx_unlock(&prof_mtx));
	drain();
	const struct os_lockprof_record *p = profile_row(prof_mtx.witness.id, OS_WITNESS_MTX);
	assert(p->acquisitions == 2 && p->contended == 1 && p->releases == 2);
	assert(p->wait_ns == 25 && p->max_wait_ns == 25);
	assert(p->hold_ns == 37 && p->max_hold_ns == 30);

	assert(rw_try_rlock(&prof_rw));
	advance_ns(3);
	assert(thread_create_on_cpu(0, profile_reader, NULL));
	assert(thread_create_on_cpu(0, profile_writer, NULL));
	thread_yield();
	advance_ns(2);
	assert(rw_runlock(&prof_rw));
	drain();
	p = profile_row(prof_rw.witness.id, OS_WITNESS_RW);
	assert(p->acquisitions == 3 && p->contended == 1 && p->releases == 3);
	assert(p->wait_ns == 6 && p->max_wait_ns == 6);
	assert(p->hold_ns == 14 + 15 + 6 && p->max_hold_ns == 15);

	struct spinlock spin = SPINLOCK_INITIALIZER;
	uint64_t flags = spinlock_lock_irqsave(&spin);
	advance_ns(41);
	spinlock_unlock_irqrestore(&spin, flags);
	p = profile_row(spin.witness_id, OS_WITNESS_SPIN);
	assert(p->acquisitions == 1 && p->releases == 1 && !p->contended);
	assert(!p->wait_ns && p->hold_ns == 41 && p->max_hold_ns == 41);
	// The contender signals from the first clock sample after its
	// failed exchange, so this test does not rely on host sleeps.
	pthread_t peer;
	flags = spinlock_lock_irqsave(&spin);
	assert(!pthread_create(&peer, NULL, contended_spin, &spin));
	while (!__atomic_load_n(&sampled, __ATOMIC_ACQUIRE))
		__asm__ volatile ("pause");
	advance_ns(17);
	spinlock_unlock_irqrestore(&spin, flags);
	assert(!pthread_join(peer, NULL));
	p = profile_row(spin.witness_id, OS_WITNESS_SPIN);
	assert(p->acquisitions == 3 && p->releases == 3 && p->contended == 1);
	assert(p->wait_ns == 17 && p->max_wait_ns == 17);
	assert(p->hold_ns == 61 && p->max_hold_ns == 41);
	puts("lockprof: mutex waits, overlapping readers and spin contention passed");
}

static void
witness_checks(void)
{
	// No held locks or active workers when enabling diagnostics.
	assert(!witness_reversals());
	witness_enable();
	spin_checks();
	snapshot_contention();
	assert(thread_create_on_cpu(0, learn_ab, NULL));
	assert(thread_create_on_cpu(0, learn_bc, NULL));
	drain();
	assert(!witness_reversals());
	assert(thread_create_on_cpu(0, reverse_order, NULL));
	drain();
	assert(witness_reversals() == 3);
	assert(thread_create_on_cpu(0, witness_lifetime, NULL));
	drain();
	assert(witness_reversals() == 5);
	puts("witness: direct and transitive lock order reversals rejected");
}

void
test_sync(void)
{
	assert(!mtx_lock(&mutex) && mtx_trylock(&mutex));
	for (uintptr_t n = 1; n <= 3; n++)
		assert(thread_create_on_cpu(0, contender, (void *)n));
	drain();
	assert(!order && mtx_owned(&mutex));
	assert(mtx_unlock(&mutex) && !mtx_trylock(&mutex));
	drain();
	assert(order == 3 && mtx_trylock(&mutex) && mtx_unlock(&mutex));
	puts("sync: mutex ownership and FIFO handoff passed");
	conditions();
	reader_writer();
	multiple();
	transitive();
	inversion();
	profile_checks();
	witness_checks();
}

enum { EXCHANGES = 10000 };
static unsigned turn, count, value, inverse = ~0U;

// Two host threads drive independent CPU queues and real kernel stacks.
void
sync_peer(void *arg)
{
	unsigned id = (uintptr_t)arg;
	for (unsigned n = 0; n < EXCHANGES; n++) {
		assert(mtx_lock(&mutex));
		while (turn != id)
			assert(cv_wait(&available, &mutex));
		assert(count++ == 2 * n + id);
		turn ^= 1;
		cv_signal(&available);
		assert(mtx_unlock(&mutex));

		assert(rw_wlock(&rw));
		value++;
		inverse = ~value;
		assert(rw_wunlock(&rw));
		assert(rw_rlock(&rw));
		assert(inverse == ~value);
		assert(rw_runlock(&rw));
	}
}

void
sync_verify(void)
{
	assert(count == 2 * EXCHANGES && value == count && !turn);
	assert(!cv_broadcast(&available));
	assert(witness_reversals() == 5);
	// Exhaust the graph after the SMP checks. Previously learned edges
	// must remain active even as new instances become untracked.
	struct mtx spare;
	for (unsigned i = 0; i <= 64 * WITNESS_WORDS; i++) {
		mtx_init(&spare);
		assert(mtx_trylock(&spare) && mtx_unlock(&spare));
	}
	assert(!spare.witness.id);
	assert(thread_create_on_cpu(0, reverse_order, NULL));
	drain();
	assert(witness_reversals() == 8);
	puts("sync: 20000 cross-CPU exchanges and protected read/write pairs passed");
}
