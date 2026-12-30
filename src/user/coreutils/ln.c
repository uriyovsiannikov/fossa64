#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	int symbolic = 0, opt;
	while ((opt = getopt(argc, argv, "s")) != -1) {
		if (opt != 's')
			goto usage;
		symbolic = 1;
	}
	if (argc - optind != 2)
		goto usage;
	const char *source = argv[optind], *dest = argv[optind + 1];
	struct stat st;
	char path[256];
	if (stat(dest, &st) == 0 && S_ISDIR(st.st_mode)) {
		size_t end = strlen(source);
		while (end && source[end - 1] == '/')
			end--;
		size_t begin = end;
		while (begin && source[begin - 1] != '/')
			begin--;
		if (begin == end || end - begin >= sizeof(path) ||
		    snprintf(path, sizeof(path), "%s/%.*s", dest, (int)(end - begin),
		    source + begin) >= (int)sizeof(path)) {
			fputs("ln: invalid destination name\n", stderr);
			return 1;
		}
		dest = path;
	}
	if ((symbolic ? symlink(source, dest) : link(source, dest)) < 0) {
		perror(dest);
		return 1;
	}
	return 0;
usage:
	fputs("usage: ln [-s] source destination\n", stderr);
	return 2;
}
