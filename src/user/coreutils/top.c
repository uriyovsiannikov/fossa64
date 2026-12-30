#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "abi/process_info.h"
#include "uptime.h"

struct snapshot {
	struct uptime_report uptime;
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
static struct termios saved;
static volatile sig_atomic_t stopped;

static void
stop(int signo)
{
	(void)signo;
	stopped = 1;
}

static void
restore(void)
{
	tcsetattr(STDIN_FILENO, TCSANOW, &saved);
	fputs("\033[?25h\033[?1049l", stdout);
}

static int
interactive(void)
{
	if (tcgetattr(STDIN_FILENO, &saved))
		return -1;
	struct termios t = saved;
	t.c_lflag &= ~(ICANON | ECHO);
	t.c_cc[VMIN] = 1;
	t.c_cc[VTIME] = 0;
	struct sigaction action = { .sa_handler = stop };
	sigemptyset(&action.sa_mask);
	if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL) ||
	    tcsetattr(STDIN_FILENO, TCSANOW, &t))
		return -1;
	if (atexit(restore)) {
		tcsetattr(STDIN_FILENO, TCSANOW, &saved);
		return -1;
	}
	fputs("\033[?1049h\033[?25l", stdout);
	fflush(stdout);
	return 0;
}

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
	if (read_uptime(&s->uptime)) {
		perror("top: uptime");
		return -1;
	}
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
display(const struct snapshot *old, const struct snapshot *now, size_t limit, size_t width)
{
	static const char *states[] = {"ready", "run", "sleep", "zombie"};
	uint64_t free_bytes = now->free_pages * pagesize;
	uint64_t used = memory > free_bytes ? memory - free_bytes : 0;
	print_uptime(&now->uptime);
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
		for (size_t j = 0; j < width && j < sizeof info->name && info->name[j]; j++) {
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
	int opt, delay = 2, displays = -1, limit = OS_PROCESS_INFO_MAX;
	int live = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
	while ((opt = getopt(argc, argv, "bd:s:n:o:")) != -1) {
		switch (opt) {
		case 'b': live = 0; break;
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
	if (live && interactive()) {
		perror("top: terminal");
		return 1;
	}
	if (!live && displays < 0)
		displays = 1;
	unsigned prev = 0;
	int wait = 250, first = 1;
	while (!stopped && displays) {
		struct pollfd input = { .fd = STDIN_FILENO, .events = POLLIN };
		int ready = poll(live ? &input : NULL, live ? 1 : 0, wait);
		if (stopped)
			break;
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			perror("top: poll");
			return 1;
		}
		if (ready) {
			char key;
			if (!(input.revents & POLLIN) || read(input.fd, &key, 1) != 1 ||
			    key == 'q' || key == 'Q' || key == 3)
				break;
			if (key == 'm' || key == 'c' || key == 'p')
				order = key;
		}
		// Resort the last full interval. Two keystrokes can be less than
		// one scheduler tick apart, leaving no denominator for CPU%.
		int redraw = ready && !first;
		struct snapshot *now = &samples[redraw ? prev : !prev];
		if (!redraw && sample(now))
			return 1;
		size_t visible = limit, width = OS_PROCESS_NAME_SIZE;
		if (live) {
			struct winsize win = {0};
			if (!ioctl(STDOUT_FILENO, TIOCGWINSZ, &win)) {
				size_t overhead = now->ncpu + 5;
				if (win.ws_row && win.ws_row < visible + overhead)
					visible = win.ws_row > overhead ? win.ws_row - overhead : 1;
				if (win.ws_col)
					width = win.ws_col > 57 ? win.ws_col - 57 : 1;
			}
			printf("\033[H\033[2JSort: %s    c CPU    m memory    p PID    q quit\n",
			    order == 'c' ? "CPU" : order == 'm' ? "memory" : "PID");
		} else if (!first)
			putchar('\n');
		display(&samples[redraw ? !prev : prev], now, visible, width);
		if (fflush(stdout) || ferror(stdout))
			return 1;
		if (redraw)
			continue;
		first = 0;
		prev = !prev;
		wait = delay * 1000;
		if (displays > 0)
			displays--;
	}
	return 0;
usage:
	fputs("usage: top [-b] [-d displays] [-s seconds] [-n rows] [-o cpu|res|pid]\n", stderr);
	return 2;
}
