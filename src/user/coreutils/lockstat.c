#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

static int by_hold;

static int
compare(const void *left, const void *right)
{
	const struct os_lockprof_record *a = left, *b = right;
	uint64_t x = by_hold ? a->hold_ns : a->wait_ns;
	uint64_t y = by_hold ? b->hold_ns : b->wait_ns;
	if (x != y)
		return x > y ? -1 : 1;
	if (a->contended != b->contended)
		return a->contended > b->contended ? -1 : 1;
	return strncmp(a->name, b->name, sizeof(a->name));
}

int
main(int argc, char **argv)
{
	int all = 0, opt;
	while ((opt = getopt(argc, argv, "aH")) != -1) {
		if (opt == 'a')
			all = 1;
		else if (opt == 'H')
			by_hold = 1;
		else
			goto usage;
	}
	if (optind != argc)
		goto usage;

	size_t bytes = 0;
	if (sysctlbyname("kern.lockprof", NULL, &bytes, NULL, 0) < 0 ||
	    bytes < sizeof(struct os_lockprof_info)) {
		perror("lockstat: kern.lockprof");
		return 1;
	}
	// The size query reserves space for registrations during the read.
	struct os_lockprof_info *info = malloc(bytes);
	if (!info) {
		perror("lockstat");
		return 1;
	}
	if (sysctlbyname("kern.lockprof", info, &bytes, NULL, 0) < 0) {
		perror("lockstat: kern.lockprof");
		free(info);
		return 1;
	}
	struct os_lockprof_record *rows = (void *)(info + 1);
	if (bytes < sizeof(*info) || info->version != OS_LOCKPROF_VERSION ||
	    info->record_size != sizeof(*rows) || info->count > info->capacity ||
	    bytes != sizeof(*info) + info->count * sizeof(*rows)) {
		fputs("lockstat: invalid profile data\n", stderr);
		free(info);
		return 1;
	}
	if (!info->enabled) {
		puts("lockstat: disabled (boot with lockprof)");
		free(info);
		return 0;
	}
	if (info->exhausted)
		fputs("lockstat: tracking capacity reached, results incomplete\n", stderr);
	if (info->tick_fallback)
		fputs("lockstat: coarse timer, short intervals may read zero\n", stderr);
	qsort(rows, info->count, sizeof(*rows), compare);
	puts("TYPE    ACQUIRES  BLOCKED   WAIT-TOTAL     WAIT-MAX   HOLD-TOTAL     HOLD-MAX  LOCK (times in ns)");
	for (unsigned i = 0; i < info->count && (all || i < 10); i++) {
		const struct os_lockprof_record *r = &rows[i];
		const char *kind = r->kind == OS_WITNESS_MTX ? "mtx" :
		    r->kind == OS_WITNESS_RW ? "rw" : "spin";
		printf("%-5s %10" PRIu64 " %8" PRIu64 " %12" PRIu64 " %12" PRIu64
		    " %12" PRIu64 " %12" PRIu64 "  %.*s\n", kind, r->acquisitions,
		    r->contended, r->wait_ns, r->max_wait_ns, r->hold_ns,
		    r->max_hold_ns, (int)sizeof(r->name), r->name);
	}
	free(info);
	return fflush(stdout) == EOF || ferror(stdout);
usage:
	fputs("usage: lockstat [-aH]\n", stderr);
	return 1;
}
