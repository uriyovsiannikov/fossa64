#include <time.h>
#include "uptime.h"

int
main(int argc, char **argv)
{
	(void)argv;
	if (argc != 1) {
		fputs("usage: uptime\n", stderr);
		return 1;
	}
	struct uptime_report report;
	if (read_uptime(&report)) {
		perror("uptime");
		return 1;
	}
	time_t now = time(NULL);
	struct tm utc;
	char clock[16];
	if (now != (time_t)-1 && gmtime_r(&now, &utc) &&
	    strftime(clock, sizeof clock, "%H:%M:%S UTC", &utc))
		printf("%s  ", clock);
	print_uptime(&report);
	return fflush(stdout) == EOF || ferror(stdout);
}
