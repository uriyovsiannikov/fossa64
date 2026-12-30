#include <errno.h>
#include <inttypes.h>
#include <sys/resource.h>
#include <stdio.h>
#include <sys/sysctl.h>
#include "abi/process_info.h"

static int
number_width(uint64_t value)
{
	int width = 1;
	while (value >= 10) {
		value /= 10;
		width++;
	}
	return width;
}

static const char *
state_name(uint32_t state)
{
	switch (state) {
	case OS_PROCESS_READY: return "ready";
	case OS_PROCESS_RUNNING: return "running";
	case OS_PROCESS_BLOCKED: return "blocked";
	case OS_PROCESS_ZOMBIE: return "zombie";
	default: return "unknown";
	}
}

int
main(int argc, char **argv)
{
	struct os_process_info processes[OS_PROCESS_INFO_MAX];
	size_t size = sizeof(processes);
	(void)argv;
	if (argc != 1) {
		fputs("usage: ps\n", stderr);
		return 1;
	}
	if (sysctlbyname("kern.proc.all", processes, &size, NULL, 0) < 0) {
		perror("ps: process snapshot");
		return 1;
	}
	size_t count = size / sizeof(processes[0]);
	int pid_width = 3, ppid_width = 4, uid_width = 3;
	for (size_t i = 0; i < count; i++) {
		int width = number_width(processes[i].pid);
		if (width > pid_width) pid_width = width;
		width = number_width(processes[i].parent_pid);
		if (width > ppid_width) ppid_width = width;
		width = number_width(processes[i].uid);
		if (width > uid_width) uid_width = width;
	}
	printf("%*s %*s %*s %3s %-7s %s\n", pid_width, "PID", ppid_width,
	    "PPID", uid_width, "UID", "NI", "STATE", "COMMAND");
	for (size_t i = 0; i < count; i++) {
		const struct os_process_info *process = &processes[i];
		// The process may exit after kern.proc.all was sampled.
		char ni[16] = "-";
		if (process->pid && process->pid <= UINT32_MAX) {
			errno = 0;
			int value = getpriority(PRIO_PROCESS, (id_t)process->pid);
			if (value != -1 || !errno)
				snprintf(ni, sizeof ni, "%d", value);
		}
		printf("%*" PRIu64 " %*" PRIu64 " %*" PRIu32 " %3s %-7s %.*s\n",
		    pid_width, process->pid, ppid_width, process->parent_pid,
		    uid_width, process->uid, ni,
		    state_name(process->state), (int)sizeof(process->name), process->name);
	}
	return fflush(stdout) == EOF || ferror(stdout) ? 1 : 0;
}
