// Host driver for two frozen revisions. Only the disk, heap and clock are simulated.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "kernel/errno.h"
#include "kernel/heap.h"
#include "kernel/log.h"
#include "kernel/silliconfs.h"

#define B SILLICONFS_BLOCK_SIZE
#define LARGE 8192U
#define SMALL 192U
#define FILE_BYTES (8U * 1024 * 1024)
#define NAMES 512U
static unsigned char disk[LARGE * B], base[LARGE * B], expected[FILE_BYTES], got[FILE_BYTES];
static struct silliconfs_device dev;
static size_t live, peak;
static unsigned reads, blocks, writes, barriers;
static uint64_t start;
static int fail_block = -1;
static bool trace;
static unsigned events;
static unsigned char images[96][SMALL * B];

static void snapshot(void)
{
	if (trace) {
		assert(events < 96 && dev.block_count == SMALL);
		memcpy(images[events++], disk, SMALL * B);
	}
}

void *kheap_alloc(size_t n)
{
	max_align_t *p = malloc(sizeof(*p) + n);
	assert(p);
	memcpy(p, &n, sizeof(n));
	live += n;
	if (live > peak)
		peak = live;
	return p + 1;
}

bool kheap_free(void *ptr)
{
	if (ptr) {
		max_align_t *p = (max_align_t *)ptr - 1;
		size_t n;
		memcpy(&n, p, sizeof(n));
		assert(live >= n);
		live -= n;
		free(p);
	}
	return true;
}

void klog(const char *s) { fputs(s, stderr); }
_Noreturn void kernel_halt(void) { abort(); }

static uint64_t ns(void)
{
	struct timespec t;
	assert(!clock_gettime(CLOCK_MONOTONIC, &t));
	return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static int read_many(void *ctx, uint32_t first, uint32_t count, void *p)
{
	(void)ctx;
	assert(count && first < dev.block_count && count <= dev.block_count - first);
	reads++;
	blocks += count;
	memcpy(p, disk + first * B, count * B);
	return 0;
}

static int read_one(void *ctx, uint32_t b, void *p)
{
	return read_many(ctx, b, 1, p);
}

static int write_one(void *ctx, uint32_t b, const void *p)
{
	(void)ctx;
	assert(b < dev.block_count);
	if ((int)b == fail_block)
		return -EIO;
	writes++;
	memcpy(disk + b * B, p, B);
	snapshot();
	return 0;
}

static int flush(void *ctx)
{
	(void)ctx;
	barriers++;
	snapshot();
	return 0;
}

static void reset(void)
{
	assert(!live);
	memcpy(disk, base, dev.block_count * B);
}

static struct vnode *mount_disk(void)
{
	struct vnode *r;
	assert(!silliconfs_mount(&dev, &r));
	return r;
}

static struct vnode *create(struct vnode *r, const char *name)
{
	struct vnode *f;
	assert(!r->operations->create(r, name, strlen(name), VNODE_REGULAR, 0644, 0, 0, &f));
	return f;
}

static struct vnode *lookup(struct vnode *r, const char *name)
{
	struct vnode *f;
	assert(!r->operations->lookup(r, name, strlen(name), &f));
	return f;
}

static void put(struct vnode *f, size_t pos, const void *p, size_t n)
{
	size_t done = 0;
	assert(!f->operations->write(f, pos, p, n, &done) && done == n);
}

static void get(struct vnode *f, size_t pos, void *p, size_t n)
{
	size_t done = 0;
	assert(!f->operations->read(f, pos, p, n, &done) && done == n);
}

static void sync_file(struct vnode *f) { assert(!f->operations->sync(f)); }

static void begin(void)
{
	reads = blocks = writes = barriers = 0;
	peak = live;
	start = ns();
}

static void end(const char *name)
{
	uint64_t elapsed = ns() - start;
	printf("time,%s,%llu,%u,%u,%u,%u,%zu,%zu\n", name,
	    (unsigned long long)elapsed, reads, blocks, writes, barriers, live, peak);
}

static unsigned seed;
static unsigned rnd(void)
{
	seed = 1664525U * seed + 1013904223U;
	return seed;
}

static void pattern(void)
{
	seed = 42;
	for (unsigned i = 0; i < FILE_BYTES; i++)
		expected[i] = rnd() >> 24;
}

static void io_bench(void)
{
	reset();
	pattern();
	begin();
	struct vnode *r = mount_disk();
	end("mount_empty");
	struct vnode *f = create(r, "f");
	begin();
	for (unsigned i = 0; i < FILE_BYTES; i += 16 * B)
		put(f, i, expected + i, 16 * B);
	sync_file(f);
	end("write_64k");
	vnode_put(f);
	vnode_put(r);
	begin();
	r = mount_disk();
	end("mount_8m");
	f = lookup(r, "f");
	begin();
	for (unsigned i = 0; i < FILE_BYTES; i += B)
		get(f, i, got + i, B);
	end("read_4k");
	assert(!memcmp(got, expected, FILE_BYTES));
	begin();
	get(f, 0, got, FILE_BYTES);
	end("read_8m");
	assert(!memcmp(got, expected, FILE_BYTES));
	for (unsigned hot = 0; hot < 2; hot++) {
		seed = 567;
		begin();
		for (unsigned i = 0; i < 4096; i++) {
			unsigned pos = ((rnd() >> 12) % (hot ? 32 : FILE_BYTES / B)) * B;
			get(f, pos, got, B);
			assert(!memcmp(got, expected + pos, B));
		}
		end(hot ? "hot_4k" : "random_4k");
	}
	for (unsigned each = 0; each < 2; each++) {
		begin();
		for (unsigned i = 0; i < 512; i++) {
			unsigned pos = (rnd() >> 10) % (FILE_BYTES - 128);
			memset(expected + pos, i, 128);
			put(f, pos, expected + pos, 128);
			if (each)
				sync_file(f);
		}
		if (!each)
			sync_file(f);
		end(each ? "overwrite_sync" : "overwrite");
	}
	vnode_put(f);
	vnode_put(r);
	r = mount_disk();
	f = lookup(r, "f");
	get(f, 0, got, FILE_BYTES);
	assert(!memcmp(got, expected, FILE_BYTES));
	begin();
	assert(!f->operations->truncate(f, 17));
	sync_file(f);
	end("truncate");
	assert(!f->operations->truncate(f, FILE_BYTES));
	get(f, 0, got, FILE_BYTES);
	memset(expected + 17, 0, FILE_BYTES - 17);
	assert(!memcmp(got, expected, FILE_BYTES));
	vnode_put(f);
	vnode_put(r);
}

static void directories(void)
{
	reset();
	struct vnode *r = mount_disk();
	char names[NAMES][24];
	for (unsigned i = 0; i < NAMES; i++)
		snprintf(names[i], sizeof(names[i]), "file%05u", i);
	begin();
	for (unsigned i = 0; i < NAMES; i++)
		vnode_put(create(r, names[i]));
	sync_file(r);
	end("create");
	vnode_put(r);
	begin();
	r = mount_disk();
	end("mount_dir");
	seed = 7;
	begin();
	for (unsigned i = 0; i < 4096; i++)
		vnode_put(lookup(r, names[(rnd() >> 16) % NAMES]));
	end("lookup");
	struct vnode *missing;
	begin();
	for (unsigned i = 0; i < 1024; i++)
		assert(r->operations->lookup(r, "absent", 6, &missing) == -ENOENT);
	end("miss");
	struct vfs_dirent e;
	begin();
	for (unsigned pass = 0; pass < 8; pass++) {
#ifdef CURRENT
		struct vfs_dir_cursor cursor = {0};
#endif
		for (unsigned i = 0; i <= NAMES + 2; i++) {
#ifdef CURRENT
			int rc = r->operations->readdir_cursor ?
			    r->operations->readdir_cursor(r, i, &e, &cursor) :
			    r->operations->readdir(r, i, &e);
#else
			int rc = r->operations->readdir(r, i, &e);
#endif
			assert(rc == (i < NAMES + 2));
			if (rc && i >= 2)
				assert(!strcmp(e.name, names[i - 2]));
		}
	}
	end("readdir");
	begin();
	for (unsigned i = 0; i < NAMES; i++)
		assert(!r->operations->remove(r, names[i], strlen(names[i]), false));
	sync_file(r);
	end("unlink");
	vnode_put(r);
	vnode_put(mount_disk());
}
int main(int argc, char **argv)
{
	assert(argc == 3);
	setbuf(stdout, NULL);
	dev = (struct silliconfs_device){
		.block_count = !strcmp(argv[1], "perf") ? LARGE : SMALL,
		.flush = flush, .read_block = read_one, .write_block = write_one,
#ifdef CURRENT
		.read_blocks = read_many, .writeback = true, .now_ns = ns,
#endif
	};
	FILE *image = fopen(argv[2], "rb");
	assert(image && fread(base, B, dev.block_count, image) == dev.block_count);
	fclose(image);
	if (dev.block_count == LARGE) {
		io_bench();
		directories();
	}
	assert(!live);
	return 0;
}

