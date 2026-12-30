#define _GNU_SOURCE
#include <errno.h>
#include <stdlib.h>
#include <sys/sysctl.h>

int getloadavg(double *values, int count)
{
	if (count < 0 || (count && !values)) {
		errno = EINVAL;
		return -1;
	}
	if (!count)
		return 0;
	struct os_loadavg load;
	size_t length = sizeof load;
	if (sysctlbyname("vm.loadavg", &load, &length, NULL, 0) < 0)
		return -1;
	if (length != sizeof load || !load.fscale) {
		errno = EIO;
		return -1;
	}
	if (count > 3)
		count = 3;
	for (int i = 0; i < count; i++)
		values[i] = (double)load.ldavg[i] / load.fscale;
	return count;
}
