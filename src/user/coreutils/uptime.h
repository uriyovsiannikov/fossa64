#ifndef COREUTILS_UPTIME_H
#define COREUTILS_UPTIME_H

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/sysctl.h>

struct uptime_report {
	uint64_t seconds;
	double load[3];
};

static int
read_uptime(struct uptime_report *report)
{
	uint64_t ns;
	size_t size = sizeof ns;
	if (sysctlbyname("kern.uptime_ns", &ns, &size, NULL, 0) < 0)
		return -1;
	if (size != sizeof ns) {
		errno = EIO;
		return -1;
	}
	report->seconds = ns / UINT64_C(1000000000);
	return getloadavg(report->load, 3) == 3 ? 0 : -1;
}

static void
print_uptime(const struct uptime_report *report)
{
	uint64_t seconds = report->seconds;
	uint64_t days = seconds / 86400;
	printf("up ");
	if (days)
		printf("%" PRIu64 " day%s, ", days, days == 1 ? "" : "s");
	printf("%02u:%02u:%02u  load averages: %.2f %.2f %.2f\n",
	    (unsigned)(seconds / 3600 % 24), (unsigned)(seconds / 60 % 60),
	    (unsigned)(seconds % 60), report->load[0], report->load[1], report->load[2]);
}

#endif
