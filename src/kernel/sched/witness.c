// Optional lock-order checker for sleepable kernel locks. No allocation
// or sleeping is permitted while a queue guard is held.
#include "kernel/witness.h"
#include "kernel/log.h"
#include "thread.h"

#define LIMIT (64U * WITNESS_WORDS)
#define BIT(n) (UINT64_C(1) << ((n) % 64))

struct node {
	uint64_t edges[WITNESS_WORDS];
	uint64_t reachable[WITNESS_WORDS];
	char name[32];
};

static struct node nodes[LIMIT];
static struct spinlock graph = SPINLOCK_INITIALIZER;
static unsigned count;
static bool enabled, exhausted;
static uint64_t reversals;

void
witness_enable(void)
{
	__atomic_store_n(&enabled, true, __ATOMIC_RELEASE);
}

uint64_t
witness_reversals(void)
{
	return __atomic_load_n(&reversals, __ATOMIC_RELAXED);
}

static bool
contains(const uint64_t *set, unsigned n)
{
	return (set[n / 64] & BIT(n)) != 0;
}

// IDs are never recycled. A new lock at an old address starts fresh.
static void
register_lock(struct witness_lock *lock, const char *kind)
{
	char *dest = nodes[count].name;
	const char *name = lock->name ? lock->name : kind;
	unsigned n = 0;
	while (name[n] && n < sizeof(nodes[0].name) - 5) {
		dest[n] = name[n];
		n++;
	}
	lock->id = ++count;
	dest[n++] = '#';
	dest[n++] = '0' + count / 100;
	dest[n++] = '0' + count / 10 % 10;
	dest[n] = '0' + count % 10;
}

// Before adding from -> to, every predecessor of from already knows
// about from. Each such row gains to and all of its descendants.
static void
learn(unsigned from, unsigned to)
{
	if (contains(nodes[from].reachable, to))
		return;
	nodes[from].edges[to / 64] |= BIT(to);
	for (unsigned i = 0; i < count; i++) {
		uint64_t *row = nodes[i].reachable;
		if (i != from && !contains(row, from))
			continue;
		row[to / 64] |= BIT(to);
		for (unsigned w = 0; w < WITNESS_WORDS; w++)
			row[w] |= nodes[to].reachable[w];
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
report(unsigned held, unsigned wanted, uint64_t flags)
{
	// At most eleven names of 31 bytes plus separators and the prefix.
	char message[512];
	__atomic_add_fetch(&reversals, 1, __ATOMIC_RELAXED);
	char *out = append(message, "WITNESS: lock order reversal, rejected ");
	out = append(out, nodes[held].name);
	out = append(out, " -> ");
	out = append(out, nodes[wanted].name);
	out = append(out, ", learned path ");
	unsigned at = wanted;
	for (unsigned depth = 0; at != held && depth < 8; depth++) {
		out = append(out, nodes[at].name);
		out = append(out, " -> ");
		for (unsigned i = 0; i < count; i++) {
			if (contains(nodes[at].edges, i) &&
			    (i == held || contains(nodes[i].reachable, held))) {
				at = i;
				break;
			}
		}
	}
	if (at != held)
		out = append(out, "... -> ");
	out = append(out, nodes[held].name);
	*out++ = '\n';
	*out = 0;
	spinlock_unlock_irqrestore(&graph, flags);
	klog(message);
}

bool
witness_enter(struct thread *self, struct witness_lock *lock,
    const char *kind, bool blocking)
{
	if (!__atomic_load_n(&enabled, __ATOMIC_ACQUIRE))
		return true;
	uint64_t flags = spinlock_lock_irqsave(&graph);
	if (!lock->id && count == LIMIT) {
		bool warn = !exhausted;
		exhausted = true;
		spinlock_unlock_irqrestore(&graph, flags);
		if (warn)
			klog("WITNESS: graph full, new locks will be untracked\n");
		return true;
	}
	if (!lock->id)
		register_lock(lock, kind);
	unsigned to = lock->id - 1;
	if (blocking) {
		// Check the entire held set before publishing any edge.
		for (unsigned w = 0; w < WITNESS_WORDS; w++) {
			uint64_t conflict = self->witness_held[w] & nodes[to].reachable[w];
			if (conflict) {
				unsigned held = w * 64 + __builtin_ctzll(conflict);
				report(held, to, flags);
				return false;
			}
		}
		for (unsigned w = 0; w < WITNESS_WORDS; w++) {
			uint64_t bits = self->witness_held[w];
			while (bits) {
				learn(w * 64 + __builtin_ctzll(bits), to);
				bits &= bits - 1;
			}
		}
	}
	self->witness_held[to / 64] |= BIT(to);
	spinlock_unlock_irqrestore(&graph, flags);
	return true;
}

void
witness_leave(struct thread *self, const struct witness_lock *lock)
{
	if (__atomic_load_n(&enabled, __ATOMIC_ACQUIRE) && lock->id) {
		unsigned id = lock->id - 1;
		self->witness_held[id / 64] &= ~BIT(id);
	}
}
