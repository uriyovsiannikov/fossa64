#ifndef KERNEL_MALLOC_H
#define KERNEL_MALLOC_H

#include "kernel/heap.h"

// Opt in only in kernel translation units without libc allocation calls.
#define malloc(size, type, flags) kmalloc((size), (type), (flags))
#define free(ptr, type) kfree((ptr), (type))

#endif
