#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/sysctl.h>
#include <unistd.h>

static int
snapshot(struct os_vmstat *s)
{
	size_t size = sizeof *s;
	if (sysctlbyname("vm.stats", s, &size, NULL, 0) < 0) {
		perror("vmstat: vm.stats");
		return -1;
	}
	if (size != sizeof *s || s->version != OS_VMSTAT_VERSION || !s->page_size) {
		fputs("vmstat: incompatible vm.stats record\n", stderr);
		return -1;
	}
	return 0;
}

static void
summary(const struct os_vmstat *s)
{
#define SHOW(field, label) printf("%16" PRIu64 "  " label "\n", s->field)
	printf("%16u  bytes per page\n", s->page_size);
	SHOW(usable_pages, "usable physical pages");
	SHOW(free_pages, "free pages");
	SHOW(allocated_total, "pages allocated");
	SHOW(freed_total, "pages released");
	SHOW(faults, "page faults");
	SHOW(runnable, "runnable user and kernel threads");
	SHOW(blocked, "blocked user threads");
	SHOW(interrupts, "interrupts");
	SHOW(syscalls, "system calls");
	SHOW(kernel_switches, "kernel context switches");
	SHOW(user_switches, "user context switches");
	SHOW(reads, "disk reads");
	SHOW(writes, "disk writes");
	SHOW(read_bytes, "bytes read");
	SHOW(written_bytes, "bytes written");
	SHOW(user_ticks, "user CPU ticks");
	SHOW(system_ticks, "system CPU ticks");
	SHOW(idle_ticks, "idle CPU ticks");
#undef SHOW
}

static void
report(const struct os_vmstat *s, const struct os_vmstat *prev)
{
#define DELTA(field) (s->field - prev->field)
	uint64_t ns = DELTA(uptime_ns);
	double rate = ns ? 1e9 / ns : 0;
	uint64_t user = DELTA(user_ticks), sys = DELTA(system_ticks);
	uint64_t idle = DELTA(idle_ticks), total = user + sys + idle;
	printf("%2" PRIu64 " %2" PRIu64 " %8" PRIu64
	    " %5.0f %5.0f %4.0f %6.0f %6.0f %5.0f %6.0f %5.0f ",
	    s->runnable, s->blocked, s->free_pages * s->page_size / 1024,
	    DELTA(allocated_total) * rate, DELTA(freed_total) * rate,
	    DELTA(faults) * rate, DELTA(read_bytes) * rate / 1024,
	    DELTA(written_bytes) * rate / 1024, DELTA(interrupts) * rate,
	    DELTA(syscalls) * rate,
	    (DELTA(kernel_switches) + DELTA(user_switches)) * rate);
	if (total)
		printf("%3.0f %3.0f %3.0f\n", 100.0 * user / total,
		    100.0 * sys / total, 100.0 * idle / total);
	else
		puts("  -   -   -");
#undef DELTA
}

static int
positive(const char *text, int max)
{
	char *end;
	errno = 0;
	long n = strtol(text, &end, 10);
	return errno || *end || n < 1 || n > max ? -1 : (int)n;
}

int
main(int argc, char **argv)
{
	int opt, totals = 0, interval = 0, count = 0;
	while ((opt = getopt(argc, argv, "sc:w:")) != -1) {
		switch (opt) {
		case 's': totals = 1; break;
		case 'c': count = positive(optarg, INT_MAX); break;
		case 'w': interval = positive(optarg, INT_MAX / 1000); break;
		default: goto usage;
		}
		if (interval < 0 || count < 0)
			goto usage;
	}
	if (optind < argc) {
		if (interval || count || argc - optind > 2)
			goto usage;
		interval = positive(argv[optind++], INT_MAX / 1000);
		if (optind < argc)
			count = positive(argv[optind], INT_MAX);
	}
	if (interval < 0 || count < 0 || (totals && (interval || count)))
		goto usage;
	if (!interval && !count)
		count = 1;
	if (!interval)
		interval = 1;
	struct os_vmstat prev = {0}, current;
	unsigned lines = 0;
	for (;;) {
		if (snapshot(&current))
			return 1;
		if (totals)
			summary(&current);
		else {
			if (lines++ % 20 == 0) {
				puts(" procs   mem KiB   pages/sec        disk KiB/s     events/sec       CPU %");
				puts(" r  b    freeK alloc  free  flt   read  write    in   call    cs  us  sy  id");
			}
			report(&current, &prev);
		}
		if (fflush(stdout) || ferror(stdout))
			return 1;
		if (count && !--count)
			return 0;
		prev = current;
		if (poll(NULL, 0, interval * 1000) < 0) {
			perror("vmstat: poll");
			return 1;
		}
	}
usage:
	fputs("usage: vmstat [-s | -w seconds -c count | seconds [count]]\n", stderr);
	return 2;
}
