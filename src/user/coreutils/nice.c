#define _XOPEN_SOURCE 700
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	int increment = 10, opt;
	while ((opt = getopt(argc, argv, "+n:")) != -1) {
		if (opt != 'n')
			goto usage;
		char *end;
		errno = 0;
		long n = strtol(optarg, &end, 10);
		if (errno || end == optarg || *end || n < INT_MIN || n > INT_MAX)
			goto usage;
		increment = (int)n;
	}
	if (optind == argc)
		goto usage;
	errno = 0;
	if (nice(increment) == -1 && errno) {
		perror("nice");
		return 125;
	}
	execvp(argv[optind], argv + optind);
	int status = errno == ENOENT ? 127 : 126;
	perror(argv[optind]);
	return status;

usage:
	fprintf(stderr, "usage: nice [-n increment] command [args ...]\n");
	return 125;
}
