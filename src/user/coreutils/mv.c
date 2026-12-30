#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// Keep each move atomic. A cross-volume rename reports EXDEV.
static int
move_one(const char *source, const char *dest, int directory)
{
	char path[256];
	if (directory) {
		size_t end = strlen(source);
		while (end && source[end - 1] == '/')
			end--;
		size_t start = end;
		while (start && source[start - 1] != '/')
			start--;
		if (start == end || end - start >= sizeof(path)) {
			fprintf(stderr, "mv: invalid source name: %s\n", source);
			return 1;
		}
		int n = snprintf(path, sizeof(path), "%s%s%.*s", dest,
		    dest[strlen(dest) - 1] == '/' ? "" : "/", (int)(end - start), source + start);
		if (n < 0 || (size_t)n >= sizeof(path)) {
			fputs("mv: destination path too long\n", stderr);
			return 1;
		}
		dest = path;
	}
	if (rename(source, dest) == 0)
		return 0;
	fprintf(stderr, "mv: %s -> %s: %s\n", source, dest, strerror(errno));
	return 1;
}

int
main(int argc, char **argv)
{
	int opt;
	while ((opt = getopt(argc, argv, "f")) != -1)
		if (opt != 'f')
			goto usage;
	if (argc - optind < 2)
		goto usage;
	const char *dest = argv[argc - 1];
	struct stat st;
	int directory = stat(dest, &st) == 0 && S_ISDIR(st.st_mode);
	if (argc - optind > 2 && !directory) {
		fprintf(stderr, "mv: %s: not a directory\n", dest);
		return 1;
	}
	int failed = 0;
	for (int i = optind; i < argc - 1; i++)
		failed |= move_one(argv[i], dest, directory);
	return failed;
usage:
	fputs("usage: mv [-f] source ... destination\n", stderr);
	return 2;
}
