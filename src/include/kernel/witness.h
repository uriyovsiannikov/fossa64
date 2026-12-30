#ifndef KERNEL_WITNESS_H
#define KERNEL_WITNESS_H

#include <stdbool.h>
#include <stdint.h>

#define WITNESS_WORDS 4U

// A name must remain valid until first use. Zero initialization is valid.
struct witness_lock {
	const char *name;
	unsigned id;
};

struct thread;
// Enable once at boot, before workers start.
void witness_enable(void);
extern bool witness_active;
static inline bool
witness_enabled(void)
{
	return __atomic_load_n(&witness_active, __ATOMIC_ACQUIRE);
}
uint64_t witness_reversals(void);
// Internal hooks called only with local maskable interrupts disabled.
bool witness_spin_enter(unsigned *id, const char *name);
void witness_spin_leave(unsigned id);
bool witness_enter(struct thread *self, struct witness_lock *lock,
    const char *kind, bool blocking);
void witness_leave(struct thread *self, const struct witness_lock *lock);

#endif
