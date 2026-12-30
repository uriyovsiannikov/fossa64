#include <fcntl.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "abi/ioctl.h"

int
main(void)
{
	int fd = open("/", O_RDONLY | O_DIRECTORY);
	if (fd < 0 || ioctl(fd, OS_SFS_TRIM, NULL) < 0) {
		perror("trim");
		return 1;
	}
	puts("TRIM_PASS");
	return close(fd) < 0;
}
