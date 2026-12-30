#ifndef KERNEL_TIMER_H
#define KERNEL_TIMER_H

#include <stdbool.h>
#include <stdint.h>

// scheduler tick source and conversions share one frequency
#define TIMER_TICK_HZ 100U
#define TIMER_TICK_NS (1000000000ULL / TIMER_TICK_HZ)
_Static_assert(1000000000ULL % TIMER_TICK_HZ == 0, "timer ticks must divide a second");

struct os_cpu_time;
// Wait for an interrupt, entering and returning with interrupts disabled.
void timer_idle_wait(void);
void timer_account(unsigned id, uint64_t cs, uint64_t rip);
void timer_cpu_time(unsigned id, struct os_cpu_time *out);

bool timer_init(uint64_t tsc_frequency_hz);
uint64_t timer_tsc_frequency(void);
uint64_t timer_ticks(void);
void timer_set_realtime_epoch(uint64_t seconds);
bool timer_realtime_epoch(uint64_t *seconds);
// per CPU scheduler tick count; AP counts use the AP idle LAPIC timer
uint64_t timer_jiffies(void);
uint64_t timer_monotonic_ns(void);
uint64_t timer_uptime_ns(void);
uint32_t timer_ap_initial_count(void);
// wait only outside locks/guards, after timer_init. temporarily enables
// interrupts and restores the caller's interrupt enable state on return
void timer_wait_for_interrupt(void);

#endif
