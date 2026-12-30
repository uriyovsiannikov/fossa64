#ifndef KERNEL_HEAP_H
#define KERNEL_HEAP_H

#include <stdbool.h>
#include <stddef.h>

bool kheap_init(void);
void *kheap_alloc(size_t size);
bool kheap_free(void *allocation);
// Release idle pages to the PMM. Returns the number of frames released.
size_t kheap_trim(void);

#endif
