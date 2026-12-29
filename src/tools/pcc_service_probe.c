/* Test-only service and controller. The live test image has no root shell. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/fossa64.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(test) do { \
	if (!(test)) { \
		fprintf(stderr, "PCC_FAIL service line=%d errno=%d %s\n", __LINE__, errno, #test); \
		exit(1); \
	} \
} while (0)

static const char policy[] = "/etc/pcc/worker.psc";
static const char config[] = "/etc/service.d/worker.conf";

static struct os_pcc_status
status(void)
{
	struct os_pcc_status info;
	size_t size = sizeof(info);
	CHECK(!sysctlbyname("kern.pcc", &info, &size, NULL, 0));
	CHECK(size == sizeof(info) && info.version == OS_PCC_STATUS_VERSION);
	return info;
}

static void
local_ipc(void)
{
	struct os_pcc_status initial = status();
	CHECK(getuid() == 1000 && getgid() == 1000);
	CHECK(initial.active && initial.guard_count == 2 && !initial.denied_calls);
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	CHECK(fd >= 0 && !close(fd));
	int pair[2];
	char ch;
	CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
	CHECK(write(pair[0], "x", 1) == 1 && read(pair[1], &ch, 1) == 1 && ch == 'x');
	CHECK(!close(pair[0]) && !close(pair[1]));
	CHECK(socket(AF_INET, SOCK_STREAM, 0) == -1 && errno == EPERM);
	CHECK(socket(AF_INET, SOCK_DGRAM, 0) == -1 && errno == EPERM);
	CHECK(socketpair(AF_INET, SOCK_STREAM, 0, pair) == -1 && errno == EPERM);
	CHECK(status().denied_calls == 3);
	puts("PCC_LOCAL_IPC_PASS");
}

static void
worker(void)
{
	CHECK(getuid() == 1000 && getgid() == 1000 && status().active);
	int input = open("/dev/null", O_RDONLY);
	CHECK(input >= 0 && !close(input));
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0) {
		CHECK(!close(pair[0]) && !close(pair[1]));
		int output = open("/dev/null", O_WRONLY);
		CHECK(output >= 0 && !close(output) && !status().guard_count);
		puts("allowed");
	} else {
		CHECK(errno == EPERM && status().guard_count == 1);
		CHECK(open("/dev/null", O_WRONLY) == -1 && errno == EPERM);
		CHECK(status().denied_calls == 2);
		puts("blocked");
	}
}

static void
control(const char *operation, const char *service, int expected)
{
	pid_t child = fork();
	CHECK(child >= 0);
	if (!child) {
		char *args[] = { "svctl", (char *)operation, (char *)service, NULL };
		execv("/bin/svctl", args);
		_exit(127);
	}
	int code;
	CHECK(waitpid(child, &code, 0) == child && WIFEXITED(code) && WEXITSTATUS(code) == expected);
}

static void
expect_log(const char *expected)
{
	char data[256] = {0};
	for (int i = 0; i < 250; i++) {
		int fd = open("/var/log/services/worker.log", O_RDONLY);
		if (fd >= 0) {
			ssize_t n = read(fd, data, sizeof(data) - 1);
			CHECK(n >= 0 && !close(fd));
			data[n] = 0;
			if (!strcmp(data, expected))
				return;
			if (strstr(data, "PCC_FAIL"))
				break;
		}
		usleep(20000);
	}
	fprintf(stderr, "PCC_FAIL worker log: %s\n", data);
	exit(1);
}

static void
replace(const char *path, const void *data, size_t size)
{
	int fd = open(path, O_WRONLY | O_TRUNC);
	CHECK(fd >= 0 && write(fd, data, size) == (ssize_t)size && !close(fd));
}

static void
controller(void)
{
	CHECK(getuid() == 0 && !status().active);
	expect_log("blocked\n");
	control("reload", NULL, 0);
	/* A malformed certificate must leave init's previous snapshot usable. */
	unsigned char allow[] = {'P','S','C',1, OS_PCC_ACCEPT,0,0,0,0,0,0,0};
	replace(policy, allow, sizeof(allow));
	control("reload", NULL, 1);
	control("restart", "worker", 0);
	expect_log("blocked\nblocked\n");
	allow[9] = 1;
	replace(policy, allow, sizeof(allow));
	CHECK(chmod(policy, 0666) == 0);
	control("reload", NULL, 1);
	CHECK(chmod(policy, 0644) == 0);
	control("reload", NULL, 0);
	control("restart", "worker", 0);
	expect_log("blocked\nblocked\nallowed\n");

	const char *bad[] = {
		"pcc=missing", "pcc=../worker", "pcc=worker\npcc=worker", "pcc=",
		"pcc_exec=missing", "pcc_exec=../worker", "pcc_exec=worker\npcc_exec=worker",
		"pcc_exec=", "pcc=worker\npcc_exec=missing",
		/* Even a valid allow-all contract requires an explicit note.
		 * This unannotated worker must keep its previous configuration. */
		"pcc_exec=worker", "pcc=worker\npcc_exec=worker"
	};
	for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
		char line[192];
		int n = snprintf(line, sizeof(line),
		    "command=/bin/libc-test worker\nuid=1000\ngid=1000\n%s\n", bad[i]);
		CHECK(n > 0 && (size_t)n < sizeof(line));
		replace(config, line, (size_t)n);
		control("reload", NULL, 1);
	}
	control("restart", "worker", 0);
	expect_log("blocked\nblocked\nallowed\nallowed\n");
	CHECK(!status().active);
	puts("PCC_SERVICES_PASS");
}

int
main(int argc, char **argv)
{
	CHECK(argc == 2);
	if (!strcmp(argv[1], "worker"))
		worker();
	else if (!strcmp(argv[1], "localipc"))
		local_ipc();
	else if (!strcmp(argv[1], "controller"))
		controller();
	else
		return 2;
	return fflush(stdout) == EOF;
}
