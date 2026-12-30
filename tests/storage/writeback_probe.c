#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#ifdef TEST_WITNESS
#include <sys/sysctl.h>
#include <errno.h>
#include <stdlib.h>

extern int lockstat_main(int, char **);

static int
probe_profile(void)
{
	size_t bytes = 0;
	if (sysctlbyname("kern.lockprof", NULL, &bytes, NULL, 0) ||
	    bytes < sizeof(struct os_lockprof_info))
		return 1;
	struct os_lockprof_info *info = malloc(bytes);
	if (!info || sysctlbyname("kern.lockprof", info, &bytes, NULL, 0))
		return 2;
	struct os_lockprof_record *rows = (void *)(info + 1);
	if (info->version != OS_LOCKPROF_VERSION || !info->enabled ||
	    info->record_size != sizeof(*rows) || info->count > info->capacity ||
	    bytes != sizeof(*info) + info->count * sizeof(*rows))
		return 3;
	int found = 0;
	for (unsigned i = 0; i < info->count; i++) {
		struct os_lockprof_record *r = &rows[i];
		if (r->kind == OS_WITNESS_MTX && !strncmp(r->name, "probe.remote#", 13) &&
		    r->acquisitions == 2 && r->contended == 1 && r->releases == 2 &&
		    r->wait_ns && r->wait_ns == r->max_wait_ns &&
		    r->max_hold_ns && r->hold_ns >= r->max_hold_ns)
			found++;
	}
	free(info);
	if (found != 1)
		return 4;
	char *args[] = { "lockstat", NULL };
	return lockstat_main(1, args);
}

static int
probe_witness(void)
{
	struct os_witness_info info;
	size_t n = sizeof(info);
	if (sysctlbyname("kern.witness", &info, &n, NULL, 0) || n != sizeof(info) ||
	    !info.enabled || info.version != OS_WITNESS_VERSION ||
	    info.sleep.violations != 1 || info.spin.violations != 1 ||
	    info.record_size != sizeof(struct os_witness_lock))
		return 1;
	if (sysctlbyname("kern.witness", NULL, &n, &info, sizeof(info)) != -1 ||
	    errno != EPERM)
		return 2;
	n = sizeof(info) + 2 * info.capacity * info.record_size;
	struct os_witness_info *snapshot = malloc(n);
	if (!snapshot || sysctlbyname("kern.witness_locks", snapshot, &n, NULL, 0))
		return 3;
	unsigned total = snapshot->sleep.count + snapshot->spin.count;
	struct os_witness_lock *rows = (struct os_witness_lock *)(snapshot + 1);
	if (n != sizeof(*snapshot) + total * sizeof(*rows))
		return 4;
	int found = 0;
	for (unsigned i = 0; i < total; i++) {
		if (!memchr(rows[i].name, 0, sizeof(rows[i].name)))
			return 5;
		if (rows[i].kind == OS_WITNESS_SPIN &&
		    !strncmp(rows[i].name, "probe.spin.left#", 16) &&
		    rows[i].violations == 1 && rows[i].acquisitions == 1 &&
		    !rows[i].holders && !rows[i].waiting)
			found++;
	}
	free(snapshot);
	return found != 1;
}
#endif

int
main(void)
{
#ifdef TEST_WITNESS
	int status = probe_witness();
	if (status)
		return 20 + status;
	status = probe_profile();
	if (status)
		return 30 + status;
#endif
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
	for (;;)
		sleep(60);
#endif
}
