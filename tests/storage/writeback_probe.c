#include <fcntl.h>
#include <string.h>
#include <unistd.h>

int
main(void)
{
	char data[4096];
	memset(data, 0x5a, sizeof(data));
	int fd = open("/pending", O_WRONLY | O_CREAT | O_EXCL, 0600);
	if (fd < 0 || write(fd, data, sizeof(data)) != sizeof(data))
		return 1;
	// Keep the only writer open without any subsequent filesystem calls.
#ifdef BUSY
	for (;;)
		__asm__ volatile ("pause");
#else
	sleep(60);
	return 2;
#endif
}
