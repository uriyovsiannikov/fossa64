#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static off_t
bytes(const char *arg)
{
	if (*arg < '0' || *arg > '9')
		return -1;
	char *end;
	errno = 0;
	unsigned long long n = strtoull(arg, &end, 10);
	if (errno)
		return -1;
	unsigned shift = 0;
	if (*end) {
		if (end[1])
			return -1;
		switch (*end) {
		case 'k': case 'K': shift = 10; break;
		case 'm': case 'M': shift = 20; break;
		case 'g': case 'G': shift = 30; break;
		default: return -1;
		}
	}
	return n > ((uint64_t)INT64_MAX >> shift) ? (off_t)-1 : (off_t)(n << shift);
}

int
main(int argc, char **argv)
{
	off_t offset = 0, length = 0;
	int mode = 0, opt;
	while ((opt = getopt(argc, argv, "kpl:o:")) != -1) {
		switch (opt) {
		case 'k': mode |= FALLOC_FL_KEEP_SIZE; break;
		case 'p': mode |= FALLOC_FL_KEEP_SIZE | FALLOC_FL_PUNCH_HOLE; break;
		case 'l': length = bytes(optarg); break;
		case 'o': offset = bytes(optarg); break;
		default: goto usage;
		}
	}
	if (argc - optind != 1 || offset < 0 || length <= 0 || offset > INT64_MAX - length)
		goto usage;
	const char *path = argv[optind];
	int fd = open(path, O_WRONLY | ((mode & FALLOC_FL_PUNCH_HOLE) ? 0 : O_CREAT), 0666);
	if (fd < 0 || fallocate(fd, mode, offset, length) < 0) {
		perror(path);
		if (fd >= 0)
			close(fd);
		return 1;
	}
	if (close(fd) < 0) {
		perror(path);
		return 1;
	}
	return 0;
usage:
	fputs("usage: fallocate [-k] [-p] [-o offset] -l length file\n"
	    "  -k  keep size    -p  punch hole and keep size\n"
	    "  sizes in bytes, optionally suffixed K, M or G (binary units)\n", stderr);
	return 2;
}
