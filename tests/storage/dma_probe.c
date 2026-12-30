#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/sysctl.h>

int iostat_main(int argc, char **argv);

static int
disk_snapshot(struct os_diskstats *d)
{
	size_t size = sizeof *d;
	return sysctlbyname("hw.diskstats", d, &size, NULL, 0) ||
	    size != sizeof *d || d->version != OS_DISKSTATS_VERSION ||
	    d->busy_ns > d->uptime_ns || d->active;
}

static int
snapshot(struct os_vmstat *s)
{
	size_t size = sizeof *s;
	return sysctlbyname("vm.stats", s, &size, NULL, 0) ||
	    size != sizeof *s || s->version != OS_VMSTAT_VERSION;
}

// Exceed the 256-block cache so the sequential pass must fetch disk data.
int
main(void)
{
	unsigned char buf[4096];
	struct os_vmstat before, flushed, after;
	struct os_diskstats start, end;
	if (disk_snapshot(&start) || snapshot(&before))
		return 7;
	int fd = open("/dma-test", O_RDWR | O_CREAT | O_EXCL, 0600);
	if (fd < 0)
		return 1;
	for (unsigned i = 0; i < 320; i++) {
		unsigned char value = i % 251 + 1;
		if (lseek(fd, i * sizeof(buf), SEEK_SET) < 0 || write(fd, &value, 1) != 1)
			return 2;
	}
	if (fsync(fd) || lseek(fd, 0, SEEK_SET) < 0)
		return 3;
	// Include filesystem metadata and journal traffic in these totals.
	if (snapshot(&flushed) || flushed.writes <= before.writes ||
	    flushed.written_bytes - before.written_bytes < 320 * sizeof buf)
		return 8;
	for (unsigned i = 0; i < 320; i++) {
		size_t n = i == 319 ? 1 : sizeof(buf);
		if (read(fd, buf, n) != (ssize_t)n || buf[0] != i % 251 + 1)
			return 4;
		for (size_t j = 1; j < n; j++)
			if (buf[j])
				return 5;
	}
	if (snapshot(&after) || after.reads <= flushed.reads ||
	    after.read_bytes - flushed.read_bytes < 320 * sizeof buf)
		return 9;
	if (close(fd))
		return 6;
	if (disk_snapshot(&end) || end.busy_ns <= start.busy_ns ||
	    end.read_ns <= start.read_ns || end.write_ns <= start.write_ns ||
	    end.errors != start.errors || end.reads - start.reads != after.reads - before.reads ||
	    end.writes - start.writes != after.writes - before.writes ||
	    end.read_bytes - start.read_bytes != after.read_bytes - before.read_bytes ||
	    end.written_bytes - start.written_bytes != after.written_bytes - before.written_bytes)
		return 10;
	char *args[] = { "iostat", "-x", end.name, NULL };
	if (iostat_main(3, args))
		return 11;
	puts("DMA_PASS");
	return 0;
}
