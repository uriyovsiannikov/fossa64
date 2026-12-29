#ifndef KERNEL_LOG_H
#define KERNEL_LOG_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

void serial_init(void);
bool serial_write(const char *buffer, size_t length);
void klog(const char *message);
void klog_u64(uint64_t value);
/* A successful status with details is shown only in verbose mode. */
void klog_status(const char *component, bool success, const char *detail);
void klog_set_verbose(bool enabled);
void klog_flush_boot_log(void);
_Noreturn void kernel_halt(void);

#endif
