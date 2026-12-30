#ifndef KERNEL_WITNESS_H
#define KERNEL_WITNESS_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define WITNESS_WORDS 4U

// A name must remain valid until first use. Zero initialization is valid.
struct witness_lock {
	const char *name;
	unsigned id;
};

struct thread;
// Enable once at boot, before workers start.
void witness_enable(void);
void lockprof_enable(void);
#define LOCK_TRACK_ORDER 1U
#define LOCK_TRACK_TIME  2U
extern unsigned lock_tracking;
static inline bool
lock_tracking_enabled(void)
{
	return __atomic_load_n(&lock_tracking, __ATOMIC_ACQUIRE) != 0;
}
static inline bool
lockprof_enabled(void)
{
	return (__atomic_load_n(&lock_tracking, __ATOMIC_ACQUIRE) & LOCK_TRACK_TIME) != 0;
}
static inline bool
witness_enabled(void)
{
	return (__atomic_load_n(&lock_tracking, __ATOMIC_ACQUIRE) & LOCK_TRACK_ORDER) != 0;
}
uint64_t witness_reversals(void);
// Internal hooks called only with local maskable interrupts disabled.
bool witness_spin_enter(unsigned *id, const char *name);
void witness_spin_leave(unsigned id);
#define LOCK_NO_WAIT UINT64_MAX
uint64_t lockprof_wait_start(void);
uint64_t witness_acquired(unsigned id, bool spin, uint64_t wait_start);
struct os_lockprof_info;
struct os_lockprof_record;
size_t lockprof_snapshot(struct os_lockprof_info *info, struct os_lockprof_record *rows);
struct os_witness_info;
struct os_witness_lock;
size_t witness_snapshot(struct os_witness_info *info, struct os_witness_lock *rows);
#define WITNESS_CAPACITY (64U * WITNESS_WORDS)
bool witness_enter(struct thread *self, struct witness_lock *lock,
    bool rw, bool blocking);
void witness_cancel(struct thread *self, const struct witness_lock *lock);
void witness_leave(struct thread *self, const struct witness_lock *lock, uint64_t start);

#endif
