#include <stdio.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	char target[256];
	if (argc != 2) {
		fputs("usage: readlink path\n", stderr);
		return 2;
	}
	ssize_t n = readlink(argv[1], target, sizeof(target));
	if (n < 0) {
		perror(argv[1]);
		return 1;
	}
	return fwrite(target, 1, (size_t)n, stdout) != (size_t)n ||
	    putchar('\n') == EOF || fflush(stdout) == EOF;
}
