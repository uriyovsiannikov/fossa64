#ifndef KERNEL_SPINLOCK_H
#define KERNEL_SPINLOCK_H

#include <stdint.h>
#include <stdbool.h>

#if defined(KERNEL_WITNESS_SPIN) && !defined(WITNESS_INTERNAL)
#include "kernel/witness.h"
#include "kernel/log.h"
#define CHECK_SPIN_ORDER
#endif

struct spinlock {
	uint32_t held;
	unsigned witness_id;
};

#define SPINLOCK_INITIALIZER { 0 }
#define SPINLOCK_IRQ_ENABLED (1ULL << 9)

// disable local maskable interrupts before spinning so an interrupt handler
// cannot deadlock on a lock held by the code it interrupted. NMI handlers must
// not acquire these locks. locks are non recursive and use acquire/release
// ordering for communication between CPUs
static inline uint64_t
spinlock_irq_save(void)
{
	uint64_t flags = 0;

#ifndef KERNEL_SPINLOCK_HOST_TEST
	__asm__ volatile ("pushfq; popq %0; cli" : "=r" (flags) : : "memory");
#endif
	return flags;
}

static inline void
spinlock_raw_lock(struct spinlock *lock)
{
	while (__atomic_exchange_n(&lock->held, 1, __ATOMIC_ACQUIRE) != 0) {
		while (__atomic_load_n(&lock->held, __ATOMIC_RELAXED) != 0)
			__asm__ volatile ("pause" : : : "memory");
	}
}

static inline void
spinlock_irq_restore(uint64_t flags)
{
#ifndef KERNEL_SPINLOCK_HOST_TEST
	if ((flags & SPINLOCK_IRQ_ENABLED) != 0)
		__asm__ volatile ("sti" : : : "memory");
#else
	(void)flags;
#endif
}

// This still waits for a busy lock. False indicates a diagnostic
// rejection, with IRQ state restored and no lock acquired.
static inline bool
spinlock_checked_irqsave(struct spinlock *lock, uint64_t *saved, const char *name)
{
	uint64_t flags = spinlock_irq_save();
#ifdef CHECK_SPIN_ORDER
	if (lock_tracking_enabled() && !witness_spin_enter(&lock->witness_id, name)) {
		spinlock_irq_restore(flags);
		return false;
	}
#else
	(void)name;
#endif
#ifdef CHECK_SPIN_ORDER
	if (lock_tracking_enabled()) {
		uint64_t start = LOCK_NO_WAIT;
		if (__atomic_exchange_n(&lock->held, 1, __ATOMIC_ACQUIRE)) {
			// Only the failed atomic acquisition establishes contention.
			start = lockprof_wait_start();
			while (__atomic_load_n(&lock->held, __ATOMIC_RELAXED))
				__asm__ volatile ("pause");
			spinlock_raw_lock(lock);
		}
		witness_acquired(lock->witness_id, true, start);
	} else
#endif
		spinlock_raw_lock(lock);
	*saved = flags;
	return true;
}

static inline uint64_t
spinlock_named_irqsave(struct spinlock *lock, const char *name)
{
	uint64_t flags;
#ifdef CHECK_SPIN_ORDER
	if (!spinlock_checked_irqsave(lock, &flags, name))
		kernel_halt();
#else
	(void)spinlock_checked_irqsave(lock, &flags, name);
#endif
	return flags;
}

#define spinlock_lock_irqsave(lock) spinlock_named_irqsave((lock), #lock)

static inline void
spinlock_unlock_irqrestore(struct spinlock *lock, uint64_t flags)
{
#ifdef CHECK_SPIN_ORDER
	if (lock_tracking_enabled())
		witness_spin_leave(lock->witness_id);
#endif
	__atomic_store_n(&lock->held, 0, __ATOMIC_RELEASE);
	spinlock_irq_restore(flags);
}

#endif
