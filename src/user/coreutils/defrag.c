#include <fcntl.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "abi/ioctl.h"

int
main(int argc, char **argv)
{
	if (argc != 2) {
		fputs("usage: defrag file\n", stderr);
		return 2;
	}
	int fd = open(argv[1], O_WRONLY);
	if (fd < 0 || ioctl(fd, OS_SFS_DEFRAG, NULL) < 0) {
		perror(argv[1]);
		if (fd >= 0)
			close(fd);
		return 1;
	}
	if (close(fd) < 0) {
		perror(argv[1]);
		return 1;
	}
	return 0;
}
