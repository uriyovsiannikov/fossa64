#include "kernel/pcc.h"
#include "kernel/pcc_native.h"

static struct pcc_program installed;
static pcc_entry native;
static uint64_t accepted, dropped;
/* Append-only. Acquire/release publishes fully initialized entries without
 * running packet code under the loader lock or requiring an unload grace period. */
static struct {
	pcc_entry entry;
	size_t instructions;
	unsigned int rank;
} extra[PCC_EXTRA_LIMIT];
static unsigned int extra_count;

bool
pcc_install(const void *image, size_t size, bool require_ipv4_arp)
{
	if (installed.count || !pcc_verify(&installed, image, size))
		return false;
	if (require_ipv4_arp && !installed.ipv4_arp) {
		installed.count = 0;
		return false;
	}
	return true;
}

bool
pcc_active(void)
{
	return installed.count != 0;
}

bool
pcc_publish_native(const struct pcc_program *program, pcc_entry entry,
    bool additional)
{
	if (!entry || !program || !program->count || program->count > PCC_LIMIT ||
	    additional != pcc_active())
		return false;
	if (!additional) {
		installed = *program;
		native = entry;
		return true;
	}
	unsigned int n = __atomic_load_n(&extra_count, __ATOMIC_RELAXED);
	if (n >= PCC_EXTRA_LIMIT)
		return false;
	extra[n].entry = entry;
	extra[n].instructions = program->count;
	extra[n].rank = program->code[0].rank;
	__atomic_store_n(&extra_count, n + 1, __ATOMIC_RELEASE);
	return true;
}

bool
pcc_accept(const uint8_t *frame, size_t length)
{
	if (!installed.count)
		return true;
	unsigned int n = __atomic_load_n(&extra_count, __ATOMIC_ACQUIRE);
	bool pass = frame && (native ? native(frame, length) == 1 :
	    pcc_evaluate(&installed, frame, length));
	for (unsigned int i = 0; pass && i < n; i++)
		pass = extra[i].entry(frame, length) == 1;
	__atomic_fetch_add(pass ? &accepted : &dropped, 1, __ATOMIC_RELAXED);
	return pass;
}

struct pcc_stats
pcc_snapshot(void)
{
	struct pcc_stats stats = {
		.instructions = installed.count,
		.native = native != NULL,
		.ipv4_arp = installed.ipv4_arp,
		.additional = __atomic_load_n(&extra_count, __ATOMIC_ACQUIRE),
		.max_steps = installed.count ? installed.code[0].rank : 0,
		.accepted = __atomic_load_n(&accepted, __ATOMIC_RELAXED),
		.dropped = __atomic_load_n(&dropped, __ATOMIC_RELAXED)
	};
	for (unsigned int i = 0; i < stats.additional; i++) {
		stats.instructions += extra[i].instructions;
		stats.max_steps += extra[i].rank;
	}
	return stats;
}
