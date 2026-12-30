#define _XOPEN_SOURCE 700
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

static int
number(const char *text, int min, int max, int *out)
{
	char *end;
	errno = 0;
	long n = strtol(text, &end, 10);
	if (errno || text == end || *end || n < min || n > max)
		return 0;
	*out = (int)n;
	return 1;
}

int
main(int argc, char **argv)
{
	int value, i = 1, failed = 0;
	int relative = argc > 1 && !strcmp(argv[1], "-n");
	if (relative)
		i++;
	if (i >= argc || !number(argv[i++], relative ? INT_MIN : -20,
	    relative ? INT_MAX : 19, &value))
		goto usage;
	if (i < argc && !strcmp(argv[i], "-p"))
		i++;
	if (i == argc)
		goto usage;
	for (; i < argc; i++) {
		int pid;
		if (!number(argv[i], 0, INT_MAX, &pid)) {
			fprintf(stderr, "renice: invalid PID %s\n", argv[i]);
			failed = 1;
			continue;
		}
		errno = 0;
		int old = getpriority(PRIO_PROCESS, pid);
		long next = relative ? (long)old + value : value;
		if (next < -20)
			next = -20;
		if (next > 19)
			next = 19;
		if ((old == -1 && errno) || setpriority(PRIO_PROCESS, pid, (int)next)) {
			fprintf(stderr, "renice: %d: %s\n", pid, strerror(errno));
			failed = 1;
			continue;
		}
		printf("%d: old priority %d, new priority %ld\n", pid, old, next);
	}
	return failed;

usage:
	fprintf(stderr, "usage: renice priority | -n increment [-p] pid ...\n");
	return 1;
}
