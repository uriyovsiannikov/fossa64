/* Disposable QEMU init for check-pcc-seal. No privilege changes to the live image. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/opensillicon.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { \
	if (!(expr)) { \
		fprintf(stderr, "PCC_FAIL line=%d errno=%d %s\n", __LINE__, errno, #expr); \
		exit(1); \
	} \
} while (0)
#define LOAD(name) os_module_load("/boot/modules/" name ".ko")

static char report[OS_SYSCTL_REPORT_MAX];
static int native;

static void
snapshot(const char *node)
{
	size_t n = sizeof(report);
	CHECK(!sysctlbyname(node, report, &n, NULL, 0) && n && !report[n - 1]);
}

static unsigned long
field(const char *key)
{
	char *start = strstr(report, key);
	CHECK(start != NULL);
	return strtoul(start + strlen(key), NULL, 10);
}

static void
traffic(unsigned int stage, unsigned int expected_pass)
{
	snapshot("net.pcc");
	CHECK(strstr(report, native ? "engine=x86_64" : "engine=vm"));
	CHECK(strstr(report, "modules=sealed"));
	CHECK(strstr(report, "contract=ipv4-arp"));
	CHECK(field("additional=") == stage);
	unsigned long pass = field("accepted="), drop = field("dropped=");
	printf("PCC_STAGE_%u\n", stage);
	fflush(stdout);
	for (int i = 0; i < 500; i++) {
		snapshot("net.pcc");
		unsigned long a = field("accepted=") - pass, d = field("dropped=") - drop;
		if (a + d >= 3) {
			CHECK(a == expected_pass && d == 3 - expected_pass);
			return;
		}
		usleep(20000);
	}
	fprintf(stderr, "PCC_FAIL waiting for frames: %s\n", report);
	exit(1);
}

int
main(void)
{
	snapshot("kern.bootargs");
	native = strstr(report, "pcc=native") != NULL;
	CHECK(native || strstr(report, "pcc=required"));
	snapshot("kern.modules");
	CHECK((strstr(report, "pcc-rx\n") != NULL) == native && strstr(report, "e1000\n"));
	CHECK(os_module_unload("e1000") == -1 && errno == EBUSY);
	CHECK(os_module_unload("pcc-rx") == -1 && errno == (native ? EBUSY : ENOENT));
	pid_t child = fork();
	CHECK(child >= 0);
	if (!child) {
		CHECK(!setgid(1000) && !setuid(1000));
		CHECK(LOAD("ipv4") == -1 && errno == EPERM);
		_exit(0);
	}
	int status;
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
	CHECK(LOAD("ordinary") == -1 && errno == EINVAL);
	CHECK(LOAD("oversize") == -1 && errno == EINVAL);
	for (unsigned int i = 0; i < 40; i++) {
		CHECK(LOAD("badtext") == -1 && errno == ENOEXEC);
		CHECK(LOAD("badproof") == -1 && errno == ENOEXEC);
	}
	traffic(0, 2);
	CHECK(LOAD("ipv4") == 0);
	CHECK(LOAD("ipv4") == -1 && errno == EEXIST);
	CHECK(os_module_unload("ipv4") == -1 && errno == EBUSY);
	traffic(1, 1);
	CHECK(LOAD("allow") == 0);
	traffic(2, 1);
	CHECK(LOAD("deny") == 0);
	traffic(3, 0);
	CHECK(LOAD("last") == 0);
	CHECK(LOAD("overflow") == -1 && errno == ENOSPC);
	traffic(4, 0);
	snapshot("kern.modules");
	CHECK(strstr(report, "ipv4\n") && !strstr(report, "bad") && !strstr(report, "overflow"));
	puts("PCC_SEAL_PASS");
	return 0;
}
