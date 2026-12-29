#ifndef KERNEL_PCC_H
#define KERNEL_PCC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Boot CPU only, before any packet processing. Failure must abort boot.
 * The verified copy is private and cannot be replaced after installation. */
bool pcc_install(const void *image, size_t size, bool require_ipv4_arp);
bool pcc_active(void);
bool pcc_accept(const uint8_t *frame, size_t length);

struct pcc_stats {
	size_t instructions;
	unsigned int max_steps;
	bool native, ipv4_arp;
	unsigned int additional;
	uint64_t accepted, dropped;
};

struct pcc_stats pcc_snapshot(void);

#endif
