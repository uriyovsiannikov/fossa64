#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

struct sample {
	struct os_diskstats *rows;
	size_t capacity, count;
};

static int
snapshot(struct sample *s)
{
	for (int retry = 0; retry < 3; retry++) {
		size_t bytes = s->capacity;
		if (bytes && !sysctlbyname("hw.diskstats", s->rows, &bytes, NULL, 0)) {
			if (bytes % sizeof *s->rows)
				break;
			s->count = bytes / sizeof *s->rows;
			for (size_t i = 0; i < s->count; i++) {
				struct os_diskstats *d = &s->rows[i];
				if (d->version != OS_DISKSTATS_VERSION ||
				    !memchr(d->name, 0, sizeof d->name)) {
					errno = EINVAL;
					return -1;
				}
			}
			return 0;
		}
		if (s->capacity && errno != ENOMEM)
			return -1;
		if (sysctlbyname("hw.diskstats", NULL, &bytes, NULL, 0))
			return -1;
		if (!bytes) {
			s->count = 0;
			return 0;
		}
		void *buf = realloc(s->rows, bytes);
		if (!buf)
			return -1;
		s->rows = buf;
		s->capacity = bytes;
	}
	errno = EIO;
	return -1;
}

static const struct os_diskstats *
find(const struct sample *s, const char *name)
{
	for (size_t i = 0; i < s->count; i++)
		if (!strcmp(s->rows[i].name, name))
			return &s->rows[i];
	return NULL;
}

static void
latency(uint64_t ns, uint64_t count)
{
	if (count)
		printf(" %7.2f", (double)ns / count / 1000);
	else
		printf(" %7s", "-");
}

static void
report(const struct os_diskstats *d, const struct sample *old, int extended)
{
	static const struct os_diskstats zero;
	const struct os_diskstats *prev = find(old, d->name);
	if (!prev)
		prev = &zero;
#define DELTA(field) (d->field - prev->field)
	uint64_t ns = DELTA(uptime_ns);
	double rate = ns ? 1e9 / ns : 0;
	uint64_t reads = DELTA(reads), writes = DELTA(writes);
	char name[sizeof d->name];
	size_t n = 0;
	for (; d->name[n]; n++) {
		unsigned char c = d->name[n];
		name[n] = c >= 32 && c < 127 ? c : '?';
	}
	name[n] = 0;
	printf("%-10s %7.1f %9.1f %9.1f", name, (reads + writes) * rate,
	    DELTA(read_bytes) * rate / 1024, DELTA(written_bytes) * rate / 1024);
	latency(DELTA(read_ns), reads);
	latency(DELTA(write_ns), writes);
	uint64_t busy = DELTA(busy_ns);
	printf(" %6.1f", ns ? 100.0 * (busy > ns ? ns : busy) / ns : 0);
	if (extended)
		printf(" %7.1f %7.1f %5" PRIu64 " %6.1f", reads * rate, writes * rate,
		    d->active, DELTA(errors) * rate);
	putchar('\n');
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
	int opt, interval = 0, count = 0, extended = 0, status = 1;
	while ((opt = getopt(argc, argv, "xc:w:")) != -1) {
		switch (opt) {
		case 'c': count = positive(optarg, INT_MAX); break;
		case 'w': interval = positive(optarg, INT_MAX / 1000); break;
		case 'x': extended = 1; break;
		default: goto usage;
		}
		if (interval < 0 || count < 0)
			goto usage;
	}
	int first = optind;
	while (optind < argc && strspn(argv[optind], "0123456789") != strlen(argv[optind]))
		optind++;
	int last = optind;
	if (optind < argc) {
		if (interval || count || argc - optind > 2)
			goto usage;
		interval = positive(argv[optind++], INT_MAX / 1000);
		if (optind < argc)
			count = positive(argv[optind], INT_MAX);
		if (interval < 0 || count < 0)
			goto usage;
	}
	if (!interval && !count)
		count = 1;
	if (!interval)
		interval = 1;

	struct sample now = {0}, old = {0};
	for (;;) {
		if (snapshot(&now)) {
			perror("iostat: hw.diskstats");
			break;
		}
		if (!now.count) {
			fputs("iostat: no disks\n", stderr);
			break;
		}
		for (int i = first; i < last; i++) {
			if (!find(&now, argv[i])) {
				fprintf(stderr, "iostat: unknown disk: %s\n", argv[i]);
				goto done;
			}
		}
		printf("%-10s %7s %9s %9s %7s %7s %6s", "device", "IOPS",
		    "rKiB/s", "wKiB/s", "r_us", "w_us", "%busy");
		if (extended)
			printf(" %7s %7s %5s %6s", "r/s", "w/s", "act", "err/s");
		putchar('\n');
		if (first == last) {
			for (size_t i = 0; i < now.count; i++)
				report(&now.rows[i], &old, extended);
		} else {
			for (int i = first; i < last; i++)
				report(find(&now, argv[i]), &old, extended);
		}
		if (fflush(stdout) || ferror(stdout))
			break;
		if (count && !--count) {
			status = 0;
			break;
		}
		struct sample tmp = old;
		old = now;
		now = tmp;
		if (poll(NULL, 0, interval * 1000) < 0) {
			perror("iostat: poll");
			break;
		}
	}
done:
	free(now.rows);
	free(old.rows);
	return status;
usage:
	fputs("usage: iostat [-x] [-w seconds] [-c count] [disk ...] [seconds [count]]\n",
	    stderr);
	return 2;
}
