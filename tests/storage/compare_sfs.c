// Host driver for two frozen revisions. Only the disk, heap and clock are simulated.
#include <assert.h>
#include <unistd.h>
#include <sys/stat.h>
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
static int backing = -1;
static _Alignas(4096) unsigned char bounce[8 * B];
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
	if (backing >= 0) {
		assert(count * B <= sizeof(bounce));
		assert(pread(backing, bounce, count * B, first * B) == (ssize_t)(count * B));
		memcpy(p, bounce, count * B);
	} else {
		memcpy(p, disk + first * B, count * B);
	}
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
	if (backing >= 0) {
		memcpy(bounce, p, B);
		assert(pwrite(backing, bounce, B, b * B) == B);
	} else {
		memcpy(disk + b * B, p, B);
	}
	snapshot();
	return 0;
}

#ifdef COMPARE_DMA
static int write_many(void *ctx, uint32_t first, uint32_t count, const void *p)
{
	assert(count && count <= 8 && first <= dev.block_count - count);
	assert((uintptr_t)p % B == 0 && !trace);
	writes += count;
	if (backing >= 0)
		assert(pwrite(backing, p, count * B, first * B) == (ssize_t)(count * B));
	else
		memcpy(disk + first * B, p, count * B);
	(void)ctx;
	return 0;
}
#endif

static int flush(void *ctx)
{
	(void)ctx;
	barriers++;
	if (backing >= 0)
		assert(!fdatasync(backing));
	snapshot();
	return 0;
}

static void reset(void)
{
	assert(!live);
	if (backing >= 0) {
		// New sparse file for each workload. Only metadata and root are nonzero.
		assert(!ftruncate(backing, 0) && !ftruncate(backing, dev.block_count * B));
		uint32_t first;
		memcpy(&first, base + 64, sizeof(first));
		assert(first < dev.block_count);
		for (unsigned i = 0; i <= first; i++)
			assert(!write_one(NULL, i, base + i * B));
		assert(!write_one(NULL, dev.block_count - 1, base + (dev.block_count - 1) * B));
		assert(!fdatasync(backing));
	} else {
		memcpy(disk, base, dev.block_count * B);
	}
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

#ifdef COMPARE_SYNC
extern uint32_t sfs_crc32(const uint8_t *, size_t);

static void crc_bench(void)
{
	pattern();
	assert(sfs_crc32((const uint8_t *)"123456789", 9) == 0xcbf43926U);
	uint32_t sum = 0;
	begin();
	for (unsigned pass = 0; pass < 4; pass++)
		for (unsigned i = 0; i < FILE_BYTES; i += B)
			sum += sfs_crc32(expected + i, B);
	end("crc_32m");
	printf("check,crc_sum,%u\n", sum);
}
#endif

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

// Preserve each complete device write and flush. Recover every prefix
// independently so a replay cannot influence the next simulated crash.
static int state(struct vnode *r, const char *name)
{
	struct vnode *f = NULL;
	int rc = r->operations->lookup(r, name, 1, &f);
	if (rc)
		return rc == -ENOENT ? 0 : -1;
	int result = -1;
	if (f->size <= 3 * B) {
		size_t n = 0;
		if (!f->operations->read(f, 0, got, 3 * B, &n) && n == f->size) {
			result = (int)n + 1;
			for (size_t i = 0; i < n; i++) {
				if (got[i] != 'A' && got[i] != 'B') {
					result = -1;
					break;
				}
				if (got[i] != got[0]) {
					result = -1;
					break;
				}
			}
			if (n && got[0] == 'B' && result > 0)
				result += 100000;
		}
	}
	vnode_put(f);
	return result;
}

static void crashes(void)
{
	const char *names[] = {"create", "append", "truncate", "unlink", "replace", "overwrite"};
	const int full = 2 * B + 1;
	const int before[] = {0, full, full, full, full, full};
	const int after[] = {1, full + B, 18, 0, 0, full + 100000};
	for (unsigned op = 0; op < 6; op++) {
		reset();
		struct vnode *r = mount_disk(), *a = NULL;
		const struct vnode_operations *ops = r->operations;
		memset(expected, 'A', 3 * B);
		if (op) {
			a = create(r, "a");
			put(a, 0, expected, 2 * B);
			sync_file(a);
			if (op == 3 || op == 4) {
				vnode_put(a);
				a = NULL;
			}
		}
		if (op == 4) {
			struct vnode *b = create(r, "b");
			memset(expected, 'B', B);
			put(b, 0, expected, B);
			sync_file(b);
			vnode_put(b);
		}
		trace = true;
		events = 0;
		snapshot();
		switch (op) {
		case 0: a = create(r, "a"); break;
		case 1: put(a, 2 * B, expected, B); break;
		case 2: assert(!ops->truncate(a, 17)); break;
		case 3: assert(!ops->remove(r, "a", 1, false)); break;
		case 4: assert(!ops->rename_file(r, "a", 1, "b", 1)); break;
		case 5:
			memset(expected, 'B', 2 * B);
			put(a, 0, expected, 2 * B);
			break;
		}
		sync_file(r);
		trace = false;
		vnode_put(a);
		vnode_put(r);
		unsigned failed = 0, partial = 0, old = 0, updated = 0;
		for (unsigned i = 0; i < events; i++) {
			assert(!live);
			memcpy(disk, images[i], SMALL * B);
			if (silliconfs_mount(&dev, &r)) {
				failed++;
				continue;
			}
			int x = state(r, "a"), y = state(r, "b");
			bool pre = x == before[op] && y == (op == 4 ? 100001 + B : 0);
			bool post = x == after[op] && y == (op == 4 ? full : 0);
			if (pre)
				old++;
			else if (post)
				updated++;
			else
				partial++;
			assert(i != 0 || pre);
			assert(i + 1 != events || post);
			vnode_put(r);
		}
		assert(old && updated && old + updated + partial + failed == events);
		printf("crash,%s,%u,%u,%u,%u,%u\n", names[op], events, old, updated, failed, partial);
	}
}

static void faults(void)
{
	reset();
	struct vnode *r = mount_disk(), *f = create(r, "a");
	size_t done = 0;
	memset(expected, 'Q', SMALL * B);
	int rc = f->operations->write(f, 0, expected, SMALL * B, &done);
	size_t visible = f->size;
	vnode_put(f);
	vnode_put(r);
	int mount_rc = silliconfs_mount(&dev, &r);
	int valid = 0;
	if (!mount_rc) {
		f = lookup(r, "a");
		size_t n = 0, extra = 0;
		valid = !rc && done > 0 && done < SMALL * B && visible == done &&
		    f->size == done && !f->operations->read(f, 0, got, done, &n) &&
		    n == done && !memcmp(got, expected, done) &&
		    f->operations->write(f, done, "x", 1, &extra) == -ENOSPC && !extra;
		vnode_put(f);
		vnode_put(r);
	}
	printf("check,enospc,%d,%d,%zu,%zu,%d\n", valid, rc, done, visible, mount_rc);

	reset();
	r = mount_disk();
	f = create(r, "a");
	memset(expected, 'A', 2 * B);
	put(f, 0, expected, 2 * B);
	sync_file(f);
	// Reject writes to the first inode table block until power is cut.
	fail_block = 3;
	rc = f->operations->truncate(f, 17);
	vnode_put(f);
	vnode_put(r);
	fail_block = -1;
	mount_rc = silliconfs_mount(&dev, &r);
	int recovered = -1;
	if (!mount_rc) {
		recovered = state(r, "a") - 1;
		vnode_put(r);
	}
	printf("check,truncate_eio,%d,%d,%d,%d\n",
	    rc == -EIO && (recovered == 17 || recovered == 2 * B), rc, mount_rc, recovered);

	reset();
	r = mount_disk();
	f = create(r, "a");
	put(f, 0, expected, B);
	sync_file(f);
	assert(!r->operations->remove(r, "a", 1, false));
	get(f, 0, got, B);
	assert(!memcmp(got, expected, B));
	memcpy(images[0], disk, SMALL * B);
	vnode_put(f);
	vnode_put(r);
	memcpy(disk, images[0], SMALL * B);
	mount_rc = silliconfs_mount(&dev, &r);
	valid = !mount_rc && !state(r, "a") && !memcmp(disk + B, base + B, 2 * B);
	if (!mount_rc)
		vnode_put(r);
	printf("check,orphan,%d,%d\n", valid, mount_rc);

	reset();
	disk[0] ^= 1;
	rc = silliconfs_mount(&dev, &r);
	if (!rc)
		vnode_put(r);
	printf("check,primary,%d,%d\n", !rc, rc);
	reset();
	disk[3 * B + 4] ^= 1; // root UID, structurally valid but wrong
	rc = silliconfs_mount(&dev, &r);
	unsigned uid = rc ? 0 : r->uid;
	if (!rc)
		vnode_put(r);
	printf("check,inode_flip,%d,%d,%u\n", rc == -EIO, rc, uid);
	reset();
	r = mount_disk();
	f = create(r, "a");
	put(f, 0, expected, B);
	fail_block = -1;
	sync_file(f);
	unsigned data = 0;
	for (unsigned i = 1; i < SMALL; i++)
		if (!memcmp(disk + i * B, expected, B))
			data = i; // home block follows any journal copies
	assert(data);
	vnode_put(f);
	vnode_put(r);
	disk[data * B] ^= 1;
	rc = silliconfs_mount(&dev, &r);
	bool detected = rc == -EIO;
	if (!rc) {
		f = lookup(r, "a");
		size_t n;
		rc = f->operations->read(f, 0, got, B, &n);
		detected = rc == -EIO || (!rc && n == B && !memcmp(got, expected, B));
		vnode_put(f);
		vnode_put(r);
	}
	printf("check,data_flip,%d,%d\n", detected, rc);
}

static unsigned used_blocks(void)
{
	if (backing >= 0)
		assert(!read_one(NULL, 1, disk + B));
	unsigned n = 0;
	for (unsigned i = 0; i < dev.block_count; i++)
		n += !!(disk[B + i / 8] & (1U << (i % 8)));
	return n;
}

static void sparse(void)
{
	reset();
	struct vnode *r = mount_disk(), *f = create(r, "f");
	memset(expected, 0, FILE_BYTES);
	unsigned used = used_blocks();
	printf("space,initial,%u,%u\n", used, dev.block_count - used);
	begin();
	for (unsigned i = 0; i < FILE_BYTES; i += B)
		put(f, i, expected, B);
	sync_file(f);
	end("zero_4k");
	printf("space,zeros,%u\n", used_blocks() - used);
	vnode_put(f);
	vnode_put(r);
	r = mount_disk();
	f = lookup(r, "f");
	get(f, 0, got, FILE_BYTES);
	assert(!memcmp(got, expected, FILE_BYTES));
	assert(!f->operations->truncate(f, 0));
	assert(used_blocks() == used);
	begin();
	for (unsigned i = 0; i < 128; i++) {
		unsigned pos = i * 16 * B + 51;
		expected[pos] = 'x';
		put(f, pos, "x", 1);
	}
	sync_file(f);
	end("sparse");
	printf("space,sparse,%u\n", used_blocks() - used);
	vnode_put(f);
	vnode_put(r);
	r = mount_disk();
	f = lookup(r, "f");
	assert(f->size == 127 * 16 * B + 52);
	get(f, 0, got, f->size);
	assert(!memcmp(got, expected, f->size));
	vnode_put(f);
	vnode_put(r);
}

static void append_small(void)
{
	reset();
	pattern();
	struct vnode *r = mount_disk(), *f = create(r, "f");
	begin();
	for (unsigned i = 0; i < 4096; i++)
		put(f, i * 256, expected + i * 256, 256);
	sync_file(f);
	end("append_256");
	vnode_put(f);
	vnode_put(r);
	r = mount_disk();
	f = lookup(r, "f");
	assert(f->size == 4096 * 256);
	get(f, 0, got, f->size);
	assert(!memcmp(got, expected, f->size));
	vnode_put(f);
	vnode_put(r);
}

// A deterministic byte model independent of disk format and file mapping.
static void mixed(void)
{
	enum { COUNT = 8, LIMIT = 64 * B };
	struct vnode *files[COUNT];
	unsigned size[COUNT] = {0};
	char name[] = "a";
	reset();
	seed = 0x5167;
	memset(expected, 0, FILE_BYTES);
	struct vnode *r = mount_disk();
	for (unsigned i = 0; i < COUNT; i++) {
		name[0] = 'a' + i;
		files[i] = create(r, name);
		assert(!files[i]->operations->chmod(files[i], 0600 + i));
		assert(!files[i]->operations->chown(files[i], 100 + i, 200 + i));
	}
	for (unsigned step = 1; step <= 4000; step++) {
		unsigned i = (rnd() >> 16) % COUNT;
		struct vnode *f = files[i];
		unsigned pos = (rnd() >> 4) % LIMIT;
		unsigned n = 1 + (rnd() >> 10) % (2 * B);
		if (n > LIMIT - pos)
			n = LIMIT - pos;
		unsigned char *model = expected + i * LIMIT;
		unsigned op = (rnd() >> 16) % 10;
		if (op < 5) {
			memset(model + pos, step, n);
			put(f, pos, model + pos, n);
			if (pos + n > size[i])
				size[i] = pos + n;
		} else if (op < 7) {
			assert(!f->operations->truncate(f, pos));
			memset(model + pos, 0, LIMIT - pos);
			size[i] = pos;
		} else if (op < 9) {
			size_t done;
			assert(!f->operations->read(f, pos, got, n, &done));
			unsigned count = pos >= size[i] ? 0 : size[i] - pos;
			assert(done == (count < n ? count : n) && !memcmp(got, model + pos, done));
		} else {
			sync_file(f);
		}
		assert(f->size == size[i]);
		if (step % 100)
			continue;
		for (unsigned j = 0; j < COUNT; j++)
			vnode_put(files[j]);
		vnode_put(r);
		assert(!live);
		r = mount_disk();
		for (unsigned j = 0; j < COUNT; j++) {
			name[0] = 'a' + j;
			f = files[j] = lookup(r, name);
			assert(f->size == size[j] && f->uid == 100 + j && f->gid == 200 + j);
			assert((f->mode & 0777) == 0600 + j);
			get(f, 0, got, size[j]);
			assert(!memcmp(got, expected + j * LIMIT, size[j]));
		}
	}
	for (unsigned j = 0; j < COUNT; j++)
		vnode_put(files[j]);
	vnode_put(r);
	printf("check,mixed,1,4000,40,320\n");
}
int main(int argc, char **argv)
{
	assert(argc == 3 || argc == 4);
	if (argc == 4) {
		assert(!strcmp(argv[1], "perf"));
		backing = atoi(argv[3]);
		struct stat st;
		assert(backing > 2 && !fstat(backing, &st));
		assert(S_ISREG(st.st_mode) && !st.st_nlink && !st.st_size);
	}
	setbuf(stdout, NULL);
	dev = (struct silliconfs_device){
		.block_count = !strcmp(argv[1], "perf") ? LARGE : SMALL,
		.flush = flush, .read_block = read_one, .write_block = write_one,
#ifdef CURRENT
		.read_blocks = read_many, .writeback = true, .now_ns = ns,
#ifdef COMPARE_DMA
		.write_blocks = write_many,
#endif
#endif
	};
	FILE *image = fopen(argv[2], "rb");
	assert(image && fread(base, B, dev.block_count, image) == dev.block_count);
	fclose(image);
#ifdef COMPARE_DIRECTORY_DMA
	assert(dev.block_count == LARGE);
	directories();
#elif defined(COMPARE_SYNC)
	assert(dev.block_count == LARGE);
	crc_bench();
	io_bench();
#else
	if (dev.block_count == LARGE) {
		io_bench();
		directories();
		sparse();
		append_small();
		if (argc == 3 && !getenv("SFS_TIMING_ONLY"))
			mixed();
	} else {
		crashes();
		faults();
	}
#endif
	assert(!live);
	return 0;
}
