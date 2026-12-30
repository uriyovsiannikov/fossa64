#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "abi/process_info.h"

struct snapshot {
	struct os_cpu_time cpu[64];
	struct os_process_stats proc[OS_PROCESS_INFO_MAX];
	size_t ncpu, nproc;
	uint64_t free_pages;
};

struct row {
	const struct os_process_stats *process;
	uint64_t ticks;
};

static struct snapshot samples[2];
static struct row rows[OS_PROCESS_INFO_MAX];
static int pagesize;
static uint64_t memory;
static char order = 'c';

static int
read_node(const char *node, void *buf, size_t size, size_t *count, size_t unit)
{
	size_t n = size;
	if (sysctlbyname(node, buf, &n, NULL, 0) < 0) {
		perror(node);
		return -1;
	}
	if (!n || n % unit || (!count && n != size)) {
		fprintf(stderr, "top: invalid record size for %s\n", node);
		return -1;
	}
	if (count)
		*count = n / unit;
	return 0;
}

static int
sample(struct snapshot *s)
{
	return read_node("kern.cp_times", s->cpu, sizeof s->cpu, &s->ncpu,
	    sizeof s->cpu[0]) ||
	    read_node("kern.proc.stats", s->proc, sizeof s->proc, &s->nproc,
	    sizeof s->proc[0]) ||
	    read_node("vm.freepages", &s->free_pages, sizeof s->free_pages,
	    NULL, sizeof s->free_pages);
}

static int
compare(const void *left, const void *right)
{
	const struct row *a = left, *b = right;
	uint64_t x = a->ticks, y = b->ticks;
	if (order == 'm') {
		x = a->process->resident_pages;
		y = b->process->resident_pages;
	}
	if (order != 'p' && x != y)
		return x > y ? -1 : 1;
	uint64_t u = a->process->info.pid, v = b->process->info.pid;
	return (u > v) - (u < v);
}

static void
percent(uint64_t ticks, uint64_t total)
{
	if (!total) {
		printf("    - ");
		return;
	}
	uint64_t value = (ticks * 1000 + total / 2) / total;
	printf("%3" PRIu64 ".%" PRIu64 "%%", value / 10, value % 10);
}

static void
display(const struct snapshot *old, const struct snapshot *now, size_t limit)
{
	static const char *states[] = {"ready", "run", "sleep", "zombie"};
	uint64_t free_bytes = now->free_pages * pagesize;
	uint64_t used = memory > free_bytes ? memory - free_bytes : 0;
	printf("Fossa64  %zu processes  %zu CPUs  |  Mem: %" PRIu64
	    "M used  %" PRIu64 "M free  %" PRIu64 "M total\n",
	    now->nproc, now->ncpu, used >> 20, free_bytes >> 20, memory >> 20);
	uint64_t elapsed = 0;
	for (size_t i = 0; i < now->ncpu; i++) {
		const struct os_cpu_time *a = &now->cpu[i];
		const struct os_cpu_time *b = &old->cpu[i];
		uint64_t user = a->user - b->user, sys = a->system - b->system;
		uint64_t idle = a->idle - b->idle;
		uint64_t total = user + sys + idle;
		if (a->id == 0)
			elapsed = total;
		printf("CPU%2u  ", a->id);
		percent(user, total);
		printf(" user  ");
		percent(sys, total);
		printf(" sys  ");
		percent(idle, total);
		puts(" idle");
	}
	for (size_t i = 0; i < now->nproc; i++) {
		const struct os_process_stats *p = &now->proc[i];
		uint64_t delta = p->user_ticks;
		for (size_t j = 0; j < old->nproc; j++) {
			if (old->proc[j].info.pid == p->info.pid) {
				delta -= old->proc[j].user_ticks;
				break;
			}
		}
		rows[i] = (struct row){ p, delta };
	}
	qsort(rows, now->nproc, sizeof rows[0], compare);
	puts("   PID   UID  THR  NI    RES(K) STATE     UTIME   CPU% COMMAND");
	for (size_t i = 0; i < now->nproc && i < limit; i++) {
		const struct os_process_stats *p = rows[i].process;
		const struct os_process_info *info = &p->info;
		uint64_t seconds = p->user_ticks / now->cpu[0].hz;
		printf("%6" PRIu64 " %5u %4u %3d %9" PRIu64 " %-6s %4" PRIu64
		    ":%02" PRIu64 " ", info->pid, info->uid, p->threads, p->nice,
		    p->resident_pages * pagesize / 1024,
		    info->state <= OS_PROCESS_ZOMBIE ? states[info->state] : "?",
		    seconds / 60, seconds % 60);
		percent(rows[i].ticks, elapsed);
		putchar(' ');
		for (size_t j = 0; j < sizeof info->name && info->name[j]; j++) {
			unsigned char c = info->name[j];
			putchar(c >= 32 && c < 127 ? c : '?');
		}
		putchar('\n');
	}
}

static int
positive(const char *text, int max)
{
	char *end;
	errno = 0;
	long n = strtol(text, &end, 10);
	return errno || *end || n < 1 || n > max ? 0 : (int)n;
}

int
main(int argc, char **argv)
{
	int opt, delay = 2, displays = 1, limit = OS_PROCESS_INFO_MAX;
	while ((opt = getopt(argc, argv, "bd:s:n:o:")) != -1) {
		switch (opt) {
		case 'b': break;
		case 'd': displays = positive(optarg, 1000000); break;
		case 's': delay = positive(optarg, 86400); break;
		case 'n': limit = positive(optarg, OS_PROCESS_INFO_MAX); break;
		case 'o':
			if (!strcmp(optarg, "cpu")) order = 'c';
			else if (!strcmp(optarg, "res")) order = 'm';
			else if (!strcmp(optarg, "pid")) order = 'p';
			else goto usage;
			break;
		default: goto usage;
		}
	}
	if (!delay || !displays || !limit || optind != argc)
		goto usage;
	if (read_node("hw.pagesize", &pagesize, sizeof pagesize, NULL, sizeof pagesize) ||
	    read_node("hw.physmem", &memory, sizeof memory, NULL, sizeof memory) ||
	    sample(&samples[0]))
		return 1;
	for (int i = 0; i < displays; i++) {
		if (poll(NULL, 0, i ? delay * 1000 : 250) < 0) {
			perror("top: poll");
			return 1;
		}
		if (sample(&samples[!(i & 1)]))
			return 1;
		if (i)
			putchar('\n');
		display(&samples[i & 1], &samples[!(i & 1)], limit);
		if (fflush(stdout) || ferror(stdout))
			return 1;
	}
	return 0;
usage:
	fputs("usage: top [-b] [-d displays] [-s seconds] [-n rows] [-o cpu|res|pid]\n", stderr);
	return 2;
}
