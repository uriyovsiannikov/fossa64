// Exercise the real vnode operations against a disposable mkfs image.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "abi/ioctl.h"
#include "kernel/errno.h"
#include "kernel/heap.h"
#include "kernel/fd.h"
#include "kernel/log.h"
#include "kernel/silliconfs.h"

#define BS SILLICONFS_BLOCK_SIZE
#define BLOCKS 96
#define LEGACY_BLOCKS 16
static unsigned char disk[BLOCKS][BS], clean[BLOCKS][BS];
static unsigned int device_reads;
static unsigned char snapshots[48][BLOCKS][BS];
static unsigned int snapshot_count;
static bool recording;

static void
snapshot(void)
{
	if (recording) {
		assert(snapshot_count < 48);
		memcpy(snapshots[snapshot_count++], disk, sizeof(disk));
	}
}

static int writes_left = -1;
static int fail_block = -1;

static size_t alloc_limit = SIZE_MAX;
void *kheap_alloc(size_t n) { return n <= alloc_limit ? malloc(n) : NULL; }
bool kheap_free(void *p) { free(p); return true; }
void process_wake_channel(void *channel) { (void)channel; }
bool terminal_input_available(void) { return false; }
void klog(const char *s) { fputs(s, stderr); }
_Noreturn void kernel_halt(void) { abort(); }

static int
read_block(void *ctx, uint32_t b, void *p)
{
	(void)ctx;
	assert(b < BLOCKS);
	device_reads++;
	memcpy(p, disk[b], BS);
	return 0;
}

static int
write_block(void *ctx, uint32_t b, const void *p)
{
	(void)ctx;
	assert(b < BLOCKS);
	if (writes_left == 0 || (int)b == fail_block)
		return -EIO;
	if (writes_left > 0)
		writes_left--;
	memcpy(disk[b], p, BS);
	snapshot();
	return 0;
}

static bool fail_flush;
static int flushes_left = -1;

static int
flush(void *ctx)
{
	(void)ctx;
	snapshot();
	if (flushes_left == 0)
		return -EIO;
	if (flushes_left > 0)
		flushes_left--;
	return fail_flush ? -EIO : 0;
}

static struct silliconfs_device device = {
	.flush = flush,
	.block_count = LEGACY_BLOCKS, .read_block = read_block, .write_block = write_block
};

static struct vnode *
mount_image(void)
{
	struct vnode *root;
	assert(silliconfs_mount(&device, &root) == 0);
	return root;
}

static struct vnode *
create(struct vnode *root, const char *name)
{
	struct vnode *file;
	assert(root->operations->create(root, name, strlen(name), VNODE_REGULAR,
	    0644, 0, 0, &file) == 0);
	return file;
}

static void
write_byte(struct vnode *file, uint64_t pos, char value)
{
	size_t n;
	assert(file->operations->write(file, pos, &value, 1, &n) == 0 && n == 1);
}

static void
check_byte(struct vnode *file, uint64_t pos, char expected)
{
	char value;
	size_t n;
	assert(file->operations->read(file, pos, &value, 1, &n) == 0 && n == 1);
	assert(value == expected);
}

static void
test_sparse(void)
{
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = create(root, "a");
	if (device.block_count == BLOCKS) {
		write_byte(file, 1037 * BS, 0);
		assert(file->size == 1037 * BS + 1);
		assert(!memcmp(disk[1], clean[1], BS));
		check_byte(file, 1037 * BS, 0);
		write_byte(file, 0, 'Y');
		write_byte(file, 0, 0);
		check_byte(file, 0, 0);
	}
	write_byte(file, 1036 * BS, 'x');
	check_byte(file, 12 * BS, 0);
	check_byte(file, 1036 * BS, 'x');
	vnode_put(file);
	vnode_put(root);
	vnode_put(mount_image());
}

static void
test_truncate(void)
{
	const uint64_t positions[] = { 0, 12 * BS, 1036 * BS };
	for (unsigned int i = 0; i < 3; i++) {
		uint64_t pos = positions[i];
		memcpy(disk, clean, sizeof(disk));
		struct vnode *root = mount_image(), *a = create(root, "a");
		write_byte(a, pos, 'A');
		write_byte(a, pos + 1, 'X');
		write_byte(a, pos + BS, 'Z');
		fail_block = 3; // inode table
		assert(a->operations->truncate(a, pos + 1) == -EIO);
		assert(a->operations->truncate(a, 0) == -EIO);
		fail_block = -1;
		struct vnode *b = create(root, "b");
		write_byte(b, 0, 'B');
		check_byte(a, pos, 'A');
		check_byte(a, pos + 1, 'X');
		check_byte(a, pos + BS, 'Z');
		assert(a->operations->truncate(a, pos + 1) == 0);
		assert(a->operations->truncate(a, pos + BS + 1) == 0);
		check_byte(a, pos + 1, 0);
		check_byte(a, pos + BS, 0);
		assert(a->operations->truncate(a, 0) == 0);
		vnode_put(a);
		vnode_put(b);
		vnode_put(root);
		assert(memcmp(disk[1], clean[1], BS) != 0);
		vnode_put(mount_image());
	}
}

static void
test_enospc(void)
{
	static char data[12 * BS];
	size_t n = 99;
	memcpy(disk, clean, sizeof(disk));
	memset(data, 'Q', sizeof(data));
	struct vnode *root = mount_image(), *file = create(root, "a");
	// Eleven data blocks. Leave one free, too few for an indirect path.
	assert(file->operations->write(file, 0, data, 10 * BS, &n) == 0);
	assert(n == 10 * BS);
	assert(file->operations->write(file, 12 * BS, data, 1, &n) == -ENOSPC);
	assert(n == 0 && file->size == 10 * BS);
	assert(file->operations->write(file, 10 * BS, data, 2 * BS, &n) == 0);
	assert(n == BS && file->size == 11 * BS);
	assert(file->operations->write(file, 11 * BS, data, 1, &n) == -ENOSPC);
	assert(n == 0);
	vnode_put(file);
	vnode_put(root);
	root = mount_image();
	assert(root->operations->lookup(root, "a", 1, &file) == 0);
	assert(file->size == 11 * BS);
	check_byte(file, 11 * BS - 1, 'Q');
	assert(file->operations->truncate(file, 12 * BS) == 0);
	check_byte(file, 11 * BS, 0);
	vnode_put(file);
	vnode_put(root);
}

static void
test_orphan(void)
{
	static unsigned char snapshot[sizeof(disk)];
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = create(root, "a");
	write_byte(file, 1036 * BS, 'A');
	assert(root->operations->remove(root, "a", 1, false) == 0);
	check_byte(file, 1036 * BS, 'A');
	write_byte(file, 0, 'B');
	memcpy(snapshot, disk, sizeof(disk));
	vnode_put(file);
	vnode_put(root);

	// Restart from the bytes present before the last close.
	memcpy(disk, snapshot, sizeof(disk));
	root = mount_image();
	assert(root->operations->lookup(root, "a", 1, &file) == -ENOENT);
	assert(memcmp(disk[1], clean[1], BS) == 0);
	assert(memcmp(disk[2], clean[2], BS) == 0);
	vnode_put(root);
	vnode_put(mount_image());

	// An unrelated lost directory entry must not trigger reclamation.
	memcpy(disk, snapshot, sizeof(disk));
	disk[3][128 + 2] = 0;
	assert(silliconfs_mount(&device, &root) == -EIO);
	assert(root == NULL);
}

static void
test_recovery_restart(void)
{
	static unsigned char snapshot[sizeof(disk)];
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = create(root, "a");
	write_byte(file, 0, 'A');
	write_byte(file, 12 * BS, 'B');
	write_byte(file, 1036 * BS, 'C');
	assert(root->operations->remove(root, "a", 1, false) == 0);
	memcpy(snapshot, disk, sizeof(disk));
	vnode_put(file);
	vnode_put(root);

	// Interrupt each successive write in mount recovery and retry.
	for (int i = 0; ; i++) {
		assert(i < 32);
		memcpy(disk, snapshot, sizeof(disk));
		writes_left = i;
		int error = silliconfs_mount(&device, &root);
		writes_left = -1;
		if (error == 0) {
			assert(i >= 9);
			vnode_put(root);
			break;
		}
		assert(error == -EIO && root == NULL);
		vnode_put(mount_image());
		assert(memcmp(disk[1], clean[1], 3 * BS) == 0);
		vnode_put(mount_image());
	}
}

static void
test_rename(void)
{
	static unsigned char snapshot[sizeof(disk)];
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *a = create(root, "a");
	struct vnode *b = create(root, "b");
	write_byte(a, 0, 'A');
	write_byte(b, 0, 'B');
	assert(root->operations->rename_file(root, "a", 1, "b", 1) == 0);
	check_byte(b, 0, 'B');
	memcpy(snapshot, disk, sizeof(disk));
	vnode_put(a);
	vnode_put(b);
	vnode_put(root);
	memcpy(disk, snapshot, sizeof(disk));
	root = mount_image();
	assert(root->operations->lookup(root, "a", 1, &a) == -ENOENT);
	assert(root->operations->lookup(root, "b", 1, &b) == 0);
	check_byte(b, 0, 'A');
	vnode_put(b);
	vnode_put(root);
	vnode_put(mount_image());
}

static void
test_barrier(void)
{
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = create(root, "a");
	write_byte(file, 0, 'A');
	fail_flush = true;
	assert(root->operations->remove(root, "a", 1, false) == -EIO);
	fail_flush = false;
	vnode_put(file);
	vnode_put(root);

	root = mount_image();
	assert(root->operations->lookup(root, "a", 1, &file) == 0);
	check_byte(file, 0, 'A');
	unsigned char bitmap[BS];
	memcpy(bitmap, disk[1], BS);
	fail_flush = true;
	assert(file->operations->truncate(file, 0) == -EIO);
	fail_flush = false;
	assert(memcmp(bitmap, disk[1], BS) == 0);
	vnode_put(file);
	vnode_put(root);
	vnode_put(mount_image());
}

static void
test_next_fit(void)
{
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = create(root, "a");
	assert(file->inode == 2);
	write_byte(file, 0, 'A');
	assert(root->operations->remove(root, "a", 1, false) == 0);
	vnode_put(file);

	file = create(root, "b");
	assert(file->inode == 3);
	write_byte(file, 0, 'B');
	assert(disk[6][0] == 'B'); // skip the hole at block 5
	for (unsigned int i = 1; i < 11; i++)
		write_byte(file, i * BS, 'Z');
	assert(disk[5][0] == 'Z');
	check_byte(file, 0, 'B');
	vnode_put(file);
	for (char name = 'c'; name <= 'h'; name++) {
		file = create(root, (char[]){ name, 0 });
		assert(file->inode == (name == 'h' ? 2U : 4U + name - 'c'));
		vnode_put(file);
	}
	assert(root->operations->create(root, "i", 1, VNODE_REGULAR,
	    0644, 0, 0, &file) == -ENOSPC);
	vnode_put(root);
	vnode_put(mount_image());
}

static void
test_cache(void)
{
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = create(root, "a");
	write_byte(file, 0, 'A');
	assert(disk[5][0] == 'A');
	vnode_put(file);
	vnode_put(root);

	root = mount_image();
	assert(root->operations->lookup(root, "a", 1, &file) == 0);
	device_reads = 0;
	for (unsigned int i = 0; i < 100; i++)
		check_byte(file, 0, 'A');
	assert(device_reads == 1);
	write_byte(file, 0, 'B');
	assert(disk[5][0] == 'B');
	check_byte(file, 0, 'B');
	assert(device_reads == 1);

	fail_block = 5;
	size_t n;
	assert(file->operations->write(file, 0, "C", 1, &n) == -EIO && n == 0);
	fail_block = -1;
	check_byte(file, 0, 'B');
	assert(device_reads == 2);
	vnode_put(file);
	vnode_put(root);
}

static void
test_cache_pressure(void)
{
	memcpy(disk, clean, sizeof(disk));
	// Only one four-way set fits. Three metadata blocks stay hot and
	// alternating data blocks evict each other.
	alloc_limit = 20 * 1024;
	struct vnode *root = mount_image(), *file = create(root, "a");
	write_byte(file, 0, 'A');
	write_byte(file, BS, 'B');
	check_byte(file, 0, 'A');
	device_reads = 0;
	check_byte(file, 0, 'A');
	assert(device_reads == 0);
	check_byte(file, BS, 'B');
	check_byte(file, 0, 'A');
	assert(device_reads == 2);
	vnode_put(file);
	vnode_put(root);

	// No set fits, but mount validation and direct I/O still work.
	alloc_limit = 8 * 1024;
	root = mount_image();
	assert(root->operations->lookup(root, "a", 1, &file) == 0);
	write_byte(file, 0, 'C');
	device_reads = 0;
	check_byte(file, 0, 'C');
	check_byte(file, 0, 'C');
	assert(device_reads == 8);
	vnode_put(file);
	vnode_put(root);
	alloc_limit = SIZE_MAX;
}

static void
test_directory_cursor(void)
{
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image();
	struct vfs_dir_cursor first = { 0 }, second = { 0 };
	struct vfs_dirent e;
	const struct vnode_operations *ops = root->operations;
	vnode_put(create(root, "a"));
	vnode_put(create(root, "b"));
	vnode_put(create(root, "c"));
	for (uint64_t i = 0; i < 4; i++) {
		uint64_t previous = first.offset;
		assert(ops->readdir_cursor(root, i, &e, &first) == 1);
		assert(first.index == i && (!i || first.offset > previous));
	}
	assert(!strcmp(e.name, "b"));
	assert(ops->readdir_cursor(root, 1, &e, &second) == 1 && !strcmp(e.name, ".."));
	assert(ops->readdir_cursor(root, 3, &e, &first) == 1 && !strcmp(e.name, "b"));
	assert(ops->remove(root, "a", 1, false) == 0);
	assert(ops->readdir_cursor(root, 3, &e, &first) == 1 && !strcmp(e.name, "c"));
	assert(ops->readdir_cursor(root, 4, &e, &first) == 0);
	assert(ops->readdir_cursor(root, 0, &e, &first) == 1 && !strcmp(e.name, "."));
	assert(ops->rename_file(root, "b", 1, "c", 1) == 0);
	assert(ops->readdir_cursor(root, 2, &e, &second) == 1 && !strcmp(e.name, "c"));
	assert(ops->readdir_cursor(root, 3, &e, &second) == 0);
	vnode_put(root);
}

static void
test_directory_blocks(void)
{
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image();
	char name[VFS_NAME_MAX + 1] = { 0 };
	memset(name, 'x', VFS_NAME_MAX);
	for (int i = 0; i < 31; i++) {
		name[0] = 'A' + i;
		vnode_put(create(root, name));
	}
	vnode_put(root);
	alloc_limit = 16384; // count actual block accesses without the cache
	root = mount_image();
	struct vfs_dir_cursor cursor = { 0 };
	struct vfs_dirent e, indexed;
	unsigned int sequential = 0, rescanned = 0;
	for (unsigned int i = 0; i < 33; i++) {
		device_reads = 0;
		assert(root->operations->readdir_cursor(root, i, &e, &cursor) == 1);
		sequential += device_reads;
		device_reads = 0;
		assert(root->operations->readdir(root, i, &indexed) == 1);
		rescanned += device_reads;
		assert(e.inode == indexed.inode && !strcmp(e.name, indexed.name));
	}
	assert(cursor.offset >= 2 * BS && sequential < rescanned);
	assert(root->operations->readdir_cursor(root, 33, &e, &cursor) == 0);
	struct vnode *hit;
	alloc_limit = SIZE_MAX; // allow the index after mounting without the block cache
	device_reads = 0;
	assert(!root->operations->lookup(root, name, strlen(name), &hit));
	vnode_put(hit);
	unsigned cold = device_reads;
	device_reads = 0;
	assert(!root->operations->lookup(root, name, strlen(name), &hit));
	vnode_put(hit);
	assert(device_reads < cold);
	assert(!root->operations->remove(root, name, strlen(name), false));
	assert(root->operations->lookup(root, name, strlen(name), &hit) == -ENOENT);
	vnode_put(create(root, name));
	alloc_limit = 1024;
	assert(!root->operations->lookup(root, name, strlen(name), &hit));
	vnode_put(hit);
	vnode_put(root);
	alloc_limit = SIZE_MAX;
}

static unsigned run_reads, run_blocks;
static bool fail_run;

static int
read_blocks(void *ctx, uint32_t first, uint32_t count, void *buffer)
{
	(void)ctx;
	assert((uintptr_t)buffer % BS == 0);
	assert(count >= 2 && count <= 8 && first <= BLOCKS - count);
	run_reads++;
	run_blocks += count;
	if (fail_run) {
		memset(buffer, 0xee, count * BS);
		return -EIO;
	}
	memcpy(buffer, &disk[first], count * BS);
	return 0;
}

static void
test_readahead(void)
{
	static unsigned char data[17 * BS], out[17 * BS];
	for (unsigned i = 0; i < sizeof(data); i++)
		data[i] = (unsigned char)(i / BS + 1);
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = create(root, "a");
	const struct vnode_operations *ops = root->operations;
	size_t done;
	assert(!ops->write(file, 0, data, sizeof(data), &done) && done == sizeof(data));
	vnode_put(file);
	vnode_put(root);

	for (unsigned mode = 0; mode < 5; mode++) {
		device.read_blocks = mode ? read_blocks : NULL;
		root = mount_image();
		assert(!ops->lookup(root, "a", 1, &file));
		run_reads = run_blocks = device_reads = 0;
		if (mode < 2) {
			for (unsigned i = 0; i < 17; i++) {
				assert(!ops->read(file, i * BS, out + i * BS, BS, &done));
				assert(done == BS);
			}
			assert(!memcmp(out, data, sizeof(data)));
			assert(device_reads == (mode ? 1U : 17U));
			assert(run_reads == (mode ? 2U : 0U));
			assert(run_blocks == (mode ? 16U : 0U));
		} else if (mode == 2) {
			check_byte(file, 8 * BS, 9);
			check_byte(file, 0, 1);
			check_byte(file, 16 * BS, 17);
			assert(!run_reads && device_reads == 3);
		} else if (mode == 3) {
			fail_run = true;
			assert(!ops->read(file, 0, out, BS, &done) && done == BS);
			check_byte(file, BS, 2);
			assert(run_reads == 1 && device_reads == 2);
			fail_run = false;
			check_byte(file, 2 * BS, 3);
		} else {
			assert(!ops->read(file, 0, out, sizeof(out), &done));
			assert(done == sizeof(out) && !memcmp(out, data, sizeof(out)));
			assert(run_reads == 2 && run_blocks == 16 && device_reads == 1);
			write_byte(file, 4 * BS, 'Z');
			check_byte(file, 4 * BS, 'Z');
		}
		vnode_put(file);
		vnode_put(root);
	}
	device.read_blocks = NULL;
}

static void
test_readahead_boundaries(void)
{
	static unsigned char data[4 * BS], out[17 * BS];
	memset(data, 'R', sizeof(data));
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = create(root, "a");
	const struct vnode_operations *ops = root->operations;
	size_t done;
	assert(!ops->write(file, 0, data, sizeof(data), &done) && done == sizeof(data));
	assert(!ops->write(file, 12 * BS, data, sizeof(data) - 7, &done));
	assert(done == sizeof(data) - 7);
	vnode_put(file);
	vnode_put(root);

	device.read_blocks = read_blocks;
	device.writeback = true;
	root = mount_image();
	assert(!ops->lookup(root, "a", 1, &file));
	write_byte(file, 2 * BS, 'W');
	run_reads = run_blocks = 0;
	memset(out, 0xff, sizeof(out));
	assert(!ops->read(file, 0, out, sizeof(out), &done));
	assert(done == 16 * BS - 7 && out[done] == 0xff);
	assert(out[2 * BS] == 'W');
	out[2 * BS] = 'R';
	assert(!memcmp(out, data, sizeof(data)));
	for (unsigned i = 4 * BS; i < 12 * BS; i++)
		assert(!out[i]);
	assert(!memcmp(out + 12 * BS, data, sizeof(data) - 7));
	// Two clean inline blocks before the dirty image, then four in the tree.
	assert(run_reads == 2 && run_blocks == 6);
	vnode_put(file);
	vnode_put(root);
	device.read_blocks = NULL;
	device.writeback = false;
}

static unsigned payload_calls, payload_blocks;

static int
write_blocks(void *ctx, uint32_t first, uint32_t count, const void *buffer)
{
	assert(count >= 2 && count <= 8 && first <= BLOCKS - count);
	assert((uintptr_t)buffer % BS == 0);
	payload_calls++;
	payload_blocks += count;
	for (unsigned i = 0; i < count; i++) {
		int error = write_block(ctx, first + i, (const uint8_t *)buffer + i * BS);
		if (error)
			return error;
	}
	return 0;
}

static void
test_payload_failure(void)
{
	memcpy(disk, clean, sizeof(disk));
	device.writeback = true;
	device.write_blocks = write_blocks;
	struct vnode *root = mount_image(), *a = create(root, "a");
	const struct vnode_operations *ops = root->operations;
	assert(!ops->sync(root));
	for (unsigned i = 0; i < 12; i++)
		write_byte(a, i * BS, 'A' + i);
	payload_blocks = payload_calls = 0;
	writes_left = 9; // Fail inside the second contiguous payload.
	assert(ops->sync(a) == -EIO && !writes_left);
	assert(payload_calls == 2 && payload_blocks >= 14);
	writes_left = -1;
	vnode_put(a);
	vnode_put(root);
	root = mount_image();
	assert(!ops->lookup(root, "a", 1, &a) && !a->size);
	vnode_put(a);
	vnode_put(root);
	device.write_blocks = NULL;
	device.writeback = false;
}

static void
test_writeback(void)
{
	memcpy(disk, clean, sizeof(disk));
	device.writeback = true;
	device.write_blocks = write_blocks;
	struct vnode *root = mount_image(), *a = create(root, "a"), *b = create(root, "b");
	const struct vnode_operations *ops = root->operations;
	size_t done = 1;
	// These crash snapshots assume both names already exist on disk.
	assert(!ops->sync(root));
	snapshot_count = 0;
	recording = true;
	payload_calls = 0;
	write_byte(a, 0, 'X');
	write_byte(b, 12 * BS, 'B');
	write_byte(a, 0, 'A');
	assert(ops->write(a, SILLICONFS_MAX_FILE_SIZE, "x", 1, &done) == -EOVERFLOW && !done);
	check_byte(a, 0, 'A');
	check_byte(b, 12 * BS, 'B');
	assert(!snapshot_count);
	snapshot();
	flushes_left = 4; // The last commit barrier also satisfies fsync.
	assert(!ops->sync(b) && !flushes_left);
	assert(payload_calls == 1);
	device.write_blocks = NULL;
	flushes_left = -1;
	recording = false;
	vnode_put(a);
	vnode_put(b);
	vnode_put(root);

	bool before = false, after = false;
	for (unsigned i = 0; i < snapshot_count; i++) {
		memcpy(disk, snapshots[i], sizeof(disk));
		root = mount_image();
		assert(!ops->lookup(root, "a", 1, &a));
		assert(!ops->lookup(root, "b", 1, &b));
		if (a->size) {
			assert(a->size == 1 && b->size == 12 * BS + 1);
			check_byte(a, 0, 'A');
			check_byte(b, 12 * BS, 'B');
			after = true;
		} else {
			assert(!b->size);
			before = true;
		}
		vnode_put(a);
		vnode_put(b);
		vnode_put(root);
	}
	assert(before && after);
	device.writeback = false;
	test_payload_failure();
	printf("writeback group: %u crash prefixes passed\n", snapshot_count);
}

// A directory must reuse the deleted file's block on this full disk.
// Before commit even the old contents must survive every crash prefix.
static void
test_directory_reuse(void)
{
	memcpy(disk, clean, sizeof(disk));
	device.writeback = true;
	device.write_blocks = write_blocks;
	struct vnode *root = mount_image(), *old = create(root, "a");
	const struct vnode_operations *ops = root->operations;
	write_byte(old, 0, 'A');
	write_byte(old, BS - 1, 'Z');
	vnode_put(old);
	struct vnode *fill = create(root, "f");
	size_t done;
	unsigned i;
	for (i = 0; i < BLOCKS; i++) {
		int error = ops->write(fill, i * BS, "x", 1, &done);
		if (error == -ENOSPC)
			break;
		assert(!error && done == 1);
	}
	assert(i < BLOCKS && !done);
	vnode_put(fill);
	assert(!ops->sync(root));

	snapshot_count = 0;
	recording = true;
	snapshot();
	struct vnode *dir = NULL;
	assert(!ops->remove(root, "a", 1, false));
	assert(ops->remove(root, "a", 1, false) == -ENOENT);
	assert(!ops->create(root, "d", 1, VNODE_DIRECTORY, 0755, 0, 0, &dir));
	assert(ops->create(root, "d", 1, VNODE_DIRECTORY, 0755, 0, 0, &old) == -EEXIST);
	vnode_put(dir);
	assert(snapshot_count == 1);
	assert(!ops->sync(root));
	recording = false;
	vnode_put(root);

	bool before = false, after = false;
	for (i = 0; i < snapshot_count; i++) {
		memcpy(disk, snapshots[i], sizeof(disk));
		root = mount_image();
		int error = ops->lookup(root, "a", 1, &old);
		if (!error) {
			check_byte(old, 0, 'A');
			check_byte(old, BS - 1, 'Z');
			assert(ops->lookup(root, "d", 1, &dir) == -ENOENT);
			vnode_put(old);
			before = true;
		} else {
			assert(error == -ENOENT && !ops->lookup(root, "d", 1, &dir));
			assert(dir->type == VNODE_DIRECTORY);
			struct vnode *parent;
			assert(!ops->lookup(dir, "..", 2, &parent) && parent == root);
			vnode_put(parent);
			vnode_put(dir);
			after = true;
		}
		vnode_put(root);
	}
	assert(before && after);
	printf("directory reuse: %u crash prefixes passed\n", snapshot_count);
	device.write_blocks = NULL;
	device.writeback = false;
}

static void
test_directory_batch(void)
{
	memcpy(disk, clean, sizeof(disk));
	device.writeback = true;
	struct vnode *root = mount_image(), *child;
	const struct vnode_operations *ops = root->operations;
	char name[] = "a";
	flushes_left = 4;
	for (unsigned i = 0; i < 16; i++) {
		name[0] = 'a' + i;
		vnode_put(create(root, name));
		assert(flushes_left == (i == 15 ? 0 : 4));
	}
	flushes_left = 4;
	for (unsigned i = 0; i < 16; i++) {
		name[0] = 'a' + i;
		assert(!ops->remove(root, name, 1, false));
		assert(flushes_left == (i == 15 ? 0 : 4));
	}
	flushes_left = 4;
	vnode_put(create(root, "keep"));
	assert(flushes_left == 4 && !ops->can_unmount(root) && !flushes_left);
	flushes_left = -1;
	assert(!ops->remove(root, "keep", 4, false));
	fail_flush = true;
	assert(ops->can_unmount(root) == -EIO);
	fail_flush = false;
	assert(ops->sync(root) == -EIO && !ops->can_unmount(root));
	vnode_put(root);
	root = mount_image();
	assert(!ops->lookup(root, "keep", 4, &child));
	vnode_put(child);
	assert(ops->lookup(root, "a", 1, &child) == -ENOENT);
	vnode_put(root);
	device.writeback = false;
}

static void
test_fsync_barriers(void)
{
	device.writeback = true;
	for (int barrier = 0; barrier <= 4; barrier++) {
		memcpy(disk, clean, sizeof(disk));
		struct vnode *root = mount_image(), *file = create(root, "a");
		const struct vnode_operations *ops = root->operations;
		write_byte(file, 0, 'X');
		flushes_left = barrier;
		assert(ops->sync(file) == (barrier == 4 ? 0 : -EIO));
		assert(!flushes_left);
		if (barrier == 4) {
			// A second fsync with no group still reaches the device.
			assert(ops->sync(file) == -EIO);
		}
		flushes_left = -1;
		assert(ops->sync(file) == (barrier == 4 ? 0 : -EIO));
		vnode_put(file);
		vnode_put(root);

		root = mount_image();
		assert(ops->lookup(root, "a", 1, &file) == (barrier ? 0 : -ENOENT));
		if (barrier) {
			check_byte(file, 0, 'X');
			vnode_put(file);
		}
		vnode_put(root);
	}
	device.writeback = false;
}

static void
test_writeback_limits(void)
{
	static unsigned char large[5 * BS];
	device.writeback = true;
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *a = create(root, "a");
	const struct vnode_operations *ops = root->operations;
	size_t done;
	assert(!ops->sync(root));
	flushes_left = 4;
	for (unsigned i = 0; i < 15; i++)
		write_byte(a, 0, 'a' + i);
	assert(flushes_left == 4);
	write_byte(a, 0, 'P');
	assert(!flushes_left);
	flushes_left = -1;
	write_byte(a, 0, 'Q');
	memset(large, 'R', sizeof(large));
	assert(!ops->write(a, 0, large, sizeof(large), &done) && done == sizeof(large));
	check_byte(a, 0, 'R');
	write_byte(a, 1, 'S');
	vnode_put(a);
	vnode_put(root);
	root = mount_image();
	assert(!ops->lookup(root, "a", 1, &a));
	check_byte(a, 0, 'R');
	check_byte(a, 1, 'S');

	for (unsigned i = 5; i < BLOCKS; i++) {
		int error = ops->write(a, i * BS, "T", 1, &done);
		if (error == -ENOSPC) {
			assert(!done && a->size == (i - 1) * BS + 1);
			break;
		}
		assert(!error && done == 1);
	}
	uint64_t last = a->size - 1;
	assert(last < (BLOCKS - 1) * BS);
	assert(!ops->sync(a));
	vnode_put(a);
	vnode_put(root);
	root = mount_image();
	assert(!ops->lookup(root, "a", 1, &a));
	check_byte(a, last, 'T');
	write_byte(a, 0, 'U');
	fail_flush = true;
	assert(ops->sync(a) == -EIO);
	fail_flush = false;
	assert(ops->write(a, 0, "V", 1, &done) == -EIO && !done);
	vnode_put(a);
	assert(!ops->can_unmount(root));
	vnode_put(root);
	root = mount_image();
	assert(!ops->lookup(root, "a", 1, &a));
	check_byte(a, 0, 'R');
	write_byte(a, 0, 'W');
	fail_flush = true;
	ops->writeback(root);
	fail_flush = false;
	// A later successful device flush must not hide a failed worker.
	assert(ops->sync(a) == -EIO);
	assert(ops->write(a, 0, "X", 1, &done) == -EIO && !done);
	vnode_put(a);
	vnode_put(root);
	root = mount_image();
	assert(!ops->lookup(root, "a", 1, &a));
	check_byte(a, 0, 'R');
	vnode_put(a);
	vnode_put(root);
	device.writeback = false;
}

// Save every write and barrier, then mount each possible crash prefix.
static void
test_journal(void)
{
	assert(clean[0][8] == 3 && clean[0][68] == 65);
	device.block_count = BLOCKS;
	for (unsigned int op = 0; op < 10; op++) {
		memcpy(disk, clean, sizeof(disk));
		struct vnode *root = mount_image(), *a = NULL, *b = NULL;
		const struct vnode_operations *ops = root->operations;
		const uint64_t pos = 1036 * BS;
		if (op != 0)
			a = create(root, "a");
		if (op >= 2)
			write_byte(a, pos, 'A');
		if (op == 9) {
			b = create(root, "b");
			write_byte(b, 0, 'B');
			write_byte(a, pos + BS + 1, 'C');
			assert(!ops->link(root, "alias", 5, a));
			assert(!ops->fallocate(a, OS_FALLOC_FL_KEEP_SIZE, pos + 4 * BS, BS));
		}
		if (op == 8) {
			write_byte(a, pos + BS - 1, 'X');
			write_byte(a, pos + BS, 'Y');
			write_byte(a, pos + 2 * BS, 'Z');
			write_byte(a, pos + 2 * BS + 1, 'B');
		}
		if (op == 6)
			write_byte(a, pos + 2 * BS, 'Z');
		if (op == 3) {
			b = create(root, "b");
			write_byte(b, 0, 'B');
		}
		snapshot_count = 0;
		recording = true;
		snapshot();
		switch (op) {
		case 0: a = create(root, "a"); break;
		case 1: write_byte(a, pos, 'A'); break;
		case 2: assert(ops->truncate(a, 0) == 0); break;
		case 3: assert(ops->rename_file(root, "a", 1, "b", 1) == 0); break;
		case 4: assert(ops->remove(root, "a", 1, false) == 0); break;
		case 5: write_byte(a, pos + 2 * BS, 'Z'); break;
		case 6: assert(!ops->truncate(a, pos + 1)); break;
		case 9: assert(!ops->ioctl(a, OS_SFS_DEFRAG, NULL)); break;
		case 7: assert(!ops->fallocate(a, 0, pos + BS, 2 * BS)); break;
		case 8: assert(!ops->fallocate(a, OS_FALLOC_FL_KEEP_SIZE |
		    OS_FALLOC_FL_PUNCH_HOLE, pos + BS - 1, BS + 2)); break;
		}
		vnode_put(a);
		vnode_put(b);
		vnode_put(root);
		recording = false;
		bool old = false, updated = false, committed = false;
		for (unsigned int i = 0; i < snapshot_count; i++) {
			memcpy(disk, snapshots[i], sizeof(disk));
			committed |= disk[clean[0][64] - 65][0] != 0;
			root = mount_image();
			assert(!disk[clean[0][64] - 65][0]);
			a = b = NULL;
			int found = ops->lookup(root, "a", 1, &a);
			assert(found == 0 || found == -ENOENT);
			bool changed = false;
			switch (op) {
			case 0:
				changed = a != NULL;
				break;
			case 1:
			case 2:
				assert(a && (a->size == 0 || a->size == pos + 1));
				if (a->size)
					check_byte(a, pos, 'A');
				changed = op == 1 ? a->size != 0 : a->size == 0;
				break;
			case 3:
				assert(ops->lookup(root, "b", 1, &b) == 0);
				if (a)
					check_byte(b, 0, 'B');
				else
					check_byte(b, pos, 'A');
				changed = !a;
				break;
			case 9: {
				struct vnode *alias;
				uint64_t where;
				assert(a && a->size == pos + BS + 2 && a->nlink == 2);
				assert(!ops->lookup(root, "alias", 5, &alias) && alias == a);
				assert(!ops->lookup(root, "b", 1, &b));
				assert(!ops->seek_region(a, 0, true, &where) && where == pos);
				check_byte(a, pos, 'A');
				check_byte(alias, pos + BS + 1, 'C');
				check_byte(b, 0, 'B');
				changed = disk[3][128 + 120] == 2;
				assert(!ops->truncate(a, pos + 5 * BS));
				assert(!ops->seek_region(a, pos + 3 * BS, true, &where));
				assert(where == pos + 4 * BS);
				vnode_put(alias);
				break;
			}
			case 7:
				assert(a && (a->size == pos + 1 || a->size == pos + 3 * BS));
				changed = a->size == pos + 3 * BS;
				check_byte(a, pos, 'A');
				if (changed)
					check_byte(a, pos + 2 * BS, 0);
				break;
			case 8: {
				uint64_t where;
				assert(a && a->size == pos + 2 * BS + 2);
				assert(!ops->seek_region(a, pos, false, &where));
				changed = where == pos + BS;
				check_byte(a, pos, 'A');
				check_byte(a, pos + BS - 1, changed ? 0 : 'X');
				check_byte(a, pos + BS, changed ? 0 : 'Y');
				check_byte(a, pos + 2 * BS, changed ? 0 : 'Z');
				check_byte(a, pos + 2 * BS + 1, 'B');
				break;
			}
			case 5:
			case 6:
				assert(a && (a->size == pos + 1 || a->size == pos + 2 * BS + 1));
				check_byte(a, pos, 'A');
				if (a->size > pos + 1)
					check_byte(a, pos + 2 * BS, 'Z');
				changed = (a->size > pos + 1) == (op == 5);
				break;
			case 4:
				if (a)
					check_byte(a, pos, 'A');
				else
					assert(!memcmp(disk[1], clean[1], 2 * BS));
				changed = !a;
				break;
			}
			assert(changed == committed);
			old |= !changed;
			updated |= changed;
			vnode_put(a);
			vnode_put(b);
			vnode_put(root);
			vnode_put(mount_image());
		}
		assert(old && updated);
		printf("journal operation %u: %u crash prefixes passed\n", op, snapshot_count);
	}
}

static void
test_move_crash(void)
{
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *dir, *child, *victim;
	const struct vnode_operations *ops = root->operations;
	assert(!ops->create(root, "d", 1, VNODE_DIRECTORY, 0755, 0, 0, &dir));
	assert(!ops->create(root, "a", 1, VNODE_DIRECTORY, 0755, 0, 0, &child));
	assert(!ops->create(dir, "b", 1, VNODE_DIRECTORY, 0755, 0, 0, &victim));
	vnode_put(create(child, "marker"));
	snapshot_count = 0;
	recording = true;
	snapshot();
	assert(!ops->move(root, "a", dir, "b"));
	vnode_put(victim);
	vnode_put(child);
	vnode_put(dir);
	vnode_put(root);
	recording = false;
	bool committed = false;
	for (unsigned i = 0; i < snapshot_count; i++) {
		memcpy(disk, snapshots[i], sizeof(disk));
		committed |= disk[clean[0][64] - 65][0] != 0;
		root = mount_image();
		struct vnode *marker = NULL, *up = NULL;
		child = NULL;
		assert(!ops->lookup(root, "d", 1, &dir));
		assert(!ops->lookup(dir, "b", 1, &victim));
		assert(ops->lookup(root, "a", 1, &child) == (committed ? -ENOENT : 0));
		struct vnode *moved = committed ? victim : child;
		assert(!ops->lookup(moved, "marker", 6, &marker));
		assert(!ops->lookup(moved, "..", 2, &up));
		assert(up == (committed ? dir : root));
		vnode_put(marker);
		vnode_put(up);
		vnode_put(child);
		vnode_put(victim);
		vnode_put(dir);
		vnode_put(root);
	}
	assert(committed);
	printf("directory replacement: %u crash prefixes passed\n", snapshot_count);
}

static bool discarded[BLOCKS];
static unsigned discard_calls;

static int
trim_free(void *ctx, uint32_t first, uint32_t count)
{
	(void)ctx;
	assert(count && first >= clean[0][64] && first + count <= (uint32_t)BLOCKS - clean[0][20]);
	assert(!disk[clean[0][64] - 65][0]);
	for (uint32_t i = first; i < first + count; i++) {
		assert(!(disk[1][i / 8] & (1U << (i % 8))) && !discarded[i]);
		discarded[i] = true;
		memset(disk[i], 0, BS);
	}
	discard_calls++;
	return 0;
}

static void
test_trim(void)
{
	memcpy(disk, clean, sizeof(disk));
	memset(discarded, 0, sizeof(discarded));
	discard_calls = 0;
	device.discard = trim_free;
	struct vnode *root = mount_image(), *a = create(root, "a"), *b = create(root, "b");
	const struct vnode_operations *ops = root->operations;
	write_byte(a, 0, 'A');
	write_byte(b, 0, 'B');
	assert(!ops->fallocate(a, OS_FALLOC_FL_KEEP_SIZE, 12 * BS, BS));
	assert(!ops->remove(root, "b", 1, false));
	vnode_put(b);
	assert(ops->ioctl(a, OS_SFS_TRIM, NULL) == -EINVAL);
	fail_flush = true;
	assert(ops->ioctl(root, OS_SFS_TRIM, NULL) == -EIO && !discard_calls);
	fail_flush = false;
	assert(!ops->ioctl(root, OS_SFS_TRIM, NULL) && discard_calls == 2);
	for (unsigned i = 0; i < BLOCKS; i++)
		assert(discarded[i] == !(disk[1][i / 8] & (1U << (i % 8))));
	check_byte(a, 0, 'A');
	vnode_put(a);
	vnode_put(root);
	device.discard = NULL;
	root = mount_image();
	assert(ops->ioctl(root, OS_SFS_TRIM, NULL) == -EOPNOTSUPP);
	vnode_put(root);
}

static void
test_defrag_failure(void)
{
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *a = create(root, "a"), *b = create(root, "b");
	const struct vnode_operations *ops = root->operations;
	write_byte(a, 0, 'A');
	write_byte(b, 0, 'B');
	write_byte(a, BS, 'C');
	uint8_t metadata[3 * BS];
	memcpy(metadata, disk[1], sizeof(metadata));
	writes_left = 1;
	assert(ops->ioctl(a, OS_SFS_DEFRAG, NULL) == -EIO);
	writes_left = -1;
	assert(!memcmp(metadata, disk[1], sizeof(metadata)));
	while (true) {
		size_t done;
		int error = ops->write(b, b->size, "Q", 1, &done);
		if (error == -ENOSPC)
			break;
		assert(!error && done == 1);
		if (b->size % BS)
			assert(!ops->truncate(b, (b->size + BS - 1) / BS * BS));
	}
	assert(ops->ioctl(a, OS_SFS_DEFRAG, NULL) == -ENOSPC);
	vnode_put(a);
	vnode_put(b);
	vnode_put(root);
	root = mount_image();
	assert(!ops->lookup(root, "a", 1, &a));
	check_byte(a, 0, 'A');
	check_byte(a, BS, 'C');
	vnode_put(a);
	vnode_put(root);
}

static void
test_ranges(void)
{
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = create(root, "a");
	const struct vnode_operations *ops = root->operations;
	const unsigned punch = OS_FALLOC_FL_KEEP_SIZE | OS_FALLOC_FL_PUNCH_HOLE;
	uint64_t where;
	uint8_t map[BS];
	for (unsigned i = 0; i < 5; i++)
		write_byte(file, (20 + i) * BS, 'A' + i);
	for (unsigned i = 0; i < 5; i++)
		write_byte(file, (40 + i) * BS, 'a' + i);
	uint64_t size = file->size;
	memcpy(map, disk[1], BS);
	assert(ops->fallocate(file, 0, 0, 40 * BS) == -ENOSPC);
	assert(file->size == size && !memcmp(map, disk[1], BS));
	assert(!ops->fallocate(file, punch, 22 * BS, BS));
	assert(!ops->fallocate(file, punch, 42 * BS, BS));
	assert(!ops->fallocate(file, OS_FALLOC_FL_KEEP_SIZE, 1036 * BS, 2 * BS));
	assert(file->size == size);
	vnode_put(file);
	vnode_put(root);
	root = mount_image();
	assert(!ops->lookup(root, "a", 1, &file) && file->size == size);
	for (unsigned i = 0; i < 5; i++) {
		check_byte(file, (20 + i) * BS, i == 2 ? 0 : 'A' + i);
		check_byte(file, (40 + i) * BS, i == 2 ? 0 : 'a' + i);
	}
	assert(!ops->seek_region(file, 20 * BS, false, &where) && where == 22 * BS);
	assert(!ops->seek_region(file, 42 * BS, true, &where) && where == 43 * BS);
	assert(!ops->fallocate(file, 0, 1036 * BS, BS));
	check_byte(file, 1036 * BS, 0);
	write_byte(file, 1036 * BS + 1, 'X');
	write_byte(file, 1036 * BS + 2, 'Y');
	assert(!ops->fallocate(file, punch, 1036 * BS + 1, 1));
	check_byte(file, 1036 * BS + 1, 0);
	check_byte(file, 1036 * BS + 2, 'Y');
	assert(!ops->fallocate(file, punch, 0, 1038 * BS));
	assert(file->size == 1037 * BS);
	assert(!memcmp(clean[1], disk[1], BS));
	assert(ops->seek_region(file, 0, true, &where) == -ENXIO);
	vnode_put(file);
	vnode_put(root);
	vnode_put(mount_image());
}

static void
test_tree_pressure(void)
{
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = create(root, "a");
	struct vnode *filler = create(root, "b");
	const struct vnode_operations *ops = root->operations;
	size_t done;
	write_byte(file, 0, 'A');
	for (unsigned i = 0; i < 23; i++)
		write_byte(filler, i * BS, 'B');
	// Two free blocks are insufficient for a new tree or double-indirect
	// path, but sufficient for a classic single-indirect entry.
	uint8_t before[BS];
	memcpy(before, disk[1], BS);
	assert(ops->write(file, 1036 * BS, "X", 1, &done) == -ENOSPC && !done);
	assert(!memcmp(before, disk[1], BS) && file->size == 1);
	write_byte(file, 12 * BS, 'C');
	assert(!disk[3][128 + 124] && disk[3][128 + 72]);
	assert(!ops->truncate(filler, 0));
	write_byte(file, 14 * BS, 'D');
	vnode_put(filler);
	vnode_put(file);
	vnode_put(root);
	root = mount_image();
	assert(!ops->lookup(root, "a", 1, &file));
	uint64_t where;
	assert(!ops->seek_region(file, BS, true, &where) && where == 12 * BS);
	assert(!ops->seek_region(file, where, false, &where) && where == 13 * BS);
	assert(!ops->seek_region(file, where, true, &where) && where == 14 * BS);
	check_byte(file, 12 * BS, 'C');
	check_byte(file, 14 * BS, 'D');
	vnode_put(file);
	vnode_put(root);
}

static void
test_extent_tree(void)
{
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = create(root, "a");
	const struct vnode_operations *ops = root->operations;
	uint64_t where, far = SILLICONFS_MAX_FILE_SIZE - 1;
	uint64_t pos = 2047ULL * BS;
	write_byte(file, 0, 'A');
	write_byte(file, pos, 'B');
	write_byte(file, pos + BS + 2, 'C');
	write_byte(file, pos + 2 * BS, 'D');
	write_byte(file, 12 * BS, 'E');
	write_byte(file, far, 'F');
	unsigned top = disk[3][128 + 124];
	assert(top && disk[top][0] && disk[top][4]);
	assert(disk[disk[top][0]][0] == 2);
	assert(disk[disk[top][4]][0] == 1 && disk[disk[top][4]][10] == 2);
	vnode_put(file);
	vnode_put(root);
	root = mount_image();
	assert(!ops->lookup(root, "a", 1, &file));
	struct fd_metadata st;
	assert(!vfs_stat_node(file, &st) && st.blocks == (6 + 1 + 3) * (BS / 512));
	check_byte(file, 12 * BS, 'E');
	check_byte(file, pos + BS + 2, 'C');
	check_byte(file, far, 'F');
	assert(!ops->seek_region(file, BS, true, &where) && where == 12 * BS);
	assert(!ops->seek_region(file, pos + 1, false, &where) && where == pos + 3 * BS);
	assert(!ops->seek_region(file, where, true, &where) && where == far + 1 - BS);
	assert(!ops->seek_region(file, far, false, &where) && where == far + 1);
	write_byte(file, pos + BS, 'X');
	assert(!ops->truncate(file, pos + BS + 1));
	assert(!ops->truncate(file, far + 1));
	check_byte(file, pos + BS, 'X');
	check_byte(file, pos + BS + 2, 0);
	assert(ops->seek_region(file, pos + 2 * BS, true, &where) == -ENXIO);
	assert(!ops->truncate(file, BS));
	assert(!disk[3][128 + 124]);
	write_byte(file, pos, 'Y');
	assert(!ops->remove(root, "a", 1, false));
	vnode_put(file);
	vnode_put(root);
	assert(!memcmp(disk[1], clean[1], 2 * BS));
	vnode_put(mount_image());
}

static void
test_extent(void)
{
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = create(root, "a");
	uint64_t pos = 1036ULL * BS;
	assert(!file->operations->truncate(file, pos + 5 * BS));
	for (int i = 0; i < 3; i++)
		write_byte(file, pos + i * BS + 1, 'a' + i);
	assert(disk[3][128 + 120] == 3);
	assert(!memcmp(disk[3] + 128 + 24, clean[3] + 128 + 24, 56));
	struct vnode *other = create(root, "b");
	write_byte(other, 0, 'X');
	write_byte(file, pos + 3 * BS, 'Z');
	vnode_put(file);
	vnode_put(other);
	vnode_put(root);
	root = mount_image();
	assert(!root->operations->lookup(root, "a", 1, &file));
	check_byte(file, pos - 1, 0);
	check_byte(file, pos + BS + 1, 'b');
	check_byte(file, pos + 3 * BS, 'Z');
	assert(!file->operations->truncate(file, pos + BS + 1));
	assert(!file->operations->truncate(file, pos + 4 * BS));
	check_byte(file, pos + 1, 'a');
	check_byte(file, pos + BS + 1, 0);
	check_byte(file, pos + 3 * BS, 0);
	vnode_put(file);
	assert(!root->operations->remove(root, "a", 1, false));
	assert(!root->operations->remove(root, "b", 1, false));
	vnode_put(root);
	assert(!memcmp(disk[1], clean[1], BS));
	vnode_put(mount_image());
}

static void
test_journal_errors(void)
{
	for (int barrier = 0; barrier < 4; barrier++) {
		memcpy(disk, clean, sizeof(disk));
		struct vnode *root = mount_image(), *file = NULL;
		const struct vnode_operations *ops = root->operations;
		flushes_left = barrier;
		assert(ops->create(root, "a", 1, VNODE_REGULAR, 0644, 0, 0,
		    &file) == -EIO && !file);
		flushes_left = -1;
		// An uncertain commit cannot be overwritten by the next change.
		assert(ops->create(root, "b", 1, VNODE_REGULAR, 0644, 0, 0,
		    &file) == -EIO);
		vnode_put(root);
		root = mount_image();
		assert(ops->lookup(root, "a", 1, &file) == (barrier ? 0 : -ENOENT));
		if (barrier)
			vnode_put(file);
		assert(ops->lookup(root, "b", 1, &file) == -ENOENT);
		vnode_put(root);
	}

	// Fail the first home write, leaving a committed create on disk.
	memcpy(disk, clean, sizeof(disk));
	struct vnode *root = mount_image(), *file = NULL;
	fail_block = 2;
	assert(root->operations->create(root, "a", 1, VNODE_REGULAR,
	    0644, 0, 0, &file) == -EIO);
	fail_block = -1;
	vnode_put(root);
	assert(disk[4][0] && disk[4][8] == 3);
	memcpy(snapshots[0], disk, sizeof(disk));
	for (int i = 0; i <= 3; i++) {
		memcpy(disk, snapshots[0], sizeof(disk));
		writes_left = i;
		assert(silliconfs_mount(&device, &root) == -EIO && !root);
		writes_left = -1;
		assert(disk[4][0]);
		root = mount_image();
		assert(root->operations->lookup(root, "a", 1, &file) == 0);
		assert(!disk[4][0]);
		vnode_put(file);
		vnode_put(root);
	}
}

static uint64_t clock_ns;
static uint64_t fake_clock(void) { return clock_ns; }

static void
test_links(void)
{
	memcpy(disk, clean, sizeof(disk));
	device.now_ns = fake_clock;
	device.writeback = true;
	clock_ns = 1000000000;
	struct vnode *root = mount_image(), *dir, *file, *alias;
	struct fd_object *fd;
	struct fd_metadata meta;
	char target[VFS_PATH_MAX];
	assert(vfs_init() && !vfs_mount("/", root));
	assert(!vfs_create_path("/d", VNODE_DIRECTORY, 0755, &dir));
	assert(!vfs_create_path("/d/a", VNODE_REGULAR, 0644, &file));
	assert(file->birthtime == clock_ns && file->nlink == 1);
	clock_ns++;
	write_byte(file, 0, 'Q');
	assert(file->mtime == clock_ns && file->ctime == clock_ns);
	flushes_left = 4;
	assert(!vfs_sync_all() && !flushes_left);
	flushes_left = 4;
	vfs_writeback_all();
	assert(flushes_left == 4);
	write_byte(file, 0, 'Q');
	assert(flushes_left == 4);
	vfs_writeback_all();
	assert(!flushes_left);
	vfs_writeback_all();
	flushes_left = -1;
	device.writeback = false;
	clock_ns++;
	check_byte(file, 0, 'Q');
	assert(file->atime == clock_ns);
	clock_ns++;
	check_byte(file, 0, 'Q');
	assert(file->atime == clock_ns - 1);
	assert(vfs_link_as(root, "bad", dir, NULL, 0, 0) == -EPERM);
	assert(vfs_link_as(root, "bad", file, NULL, 10, 10) == -EPERM);
	assert(!vfs_link_as(root, "alias", file, NULL, 0, 0));
	assert(file->nlink == 2 && file->ctime == clock_ns);
	assert(!vfs_lookup("/alias", &alias) && alias == file);
	vnode_put(alias);
	assert(!vfs_link_as(dir, "rel", NULL, "../alias", 0, 0));
	assert(!vfs_link_as(root, "abs", NULL, "/d/rel", 0, 0));
	assert(!vfs_lookup("/abs", &alias) && alias == file);
	vnode_put(alias);
	assert(!vfs_walk_as(dir, "rel", 0, 0, false, &alias));
	assert(alias->type == VNODE_SYMLINK && alias->size == 8);
	assert(!alias->operations->readlink(alias, target) && !strcmp(target, "../alias"));
	vnode_put(alias);
	assert(vfs_open("/abs", OS_O_NOFOLLOW, 0, &fd) == -ELOOP);
	assert(vfs_open("/abs", OS_O_CREAT | OS_O_EXCL, 0644, &fd) == -EEXIST);
	assert(!vfs_link_as(root, "dlink", NULL, "/d", 0, 0));
	assert(vfs_remove_path_as("/dlink/", false, 0, 0) == -ENOTDIR);
	assert(vfs_remove_path_as("/dlink/", true, 0, 0) == -ENOTDIR);
	assert(!vfs_remove_path_as("/dlink", false, 0, 0));
	assert(!vfs_link_as(root, "loop", NULL, "loop", 0, 0));
	assert(vfs_lookup("/loop", &alias) == -ELOOP);
	assert(!vfs_link_as(root, "dangling", NULL, "d/new", 0, 0));
	assert(!vfs_open("/dangling", OS_O_CREAT, 0644, &fd));
	fd_object_put(fd);
	assert(!vfs_lookup("/d/new", &alias));
	vnode_put(alias);
	vnode_put(file);
	vnode_put(dir);
	vnode_put(root);

	root = mount_image();
	assert(!vfs_replace_root(root));
	assert(!vfs_open("/abs", OS_O_RDONLY, 0, &fd));
	assert(!fd_object_stat(fd, &meta) && meta.nlink == 2);
	assert(meta.birthtime == 1000000000 && meta.mtime == 1000000001);
	assert(!vfs_remove_path_as("/d/a", false, 0, 0));
	assert(!fd_object_stat(fd, &meta) && meta.nlink == 1);
	assert(!vfs_lookup("/abs", &file));
	check_byte(file, 0, 'Q');
	assert(!vfs_remove_path_as("/alias", false, 0, 0));
	assert(!fd_object_stat(fd, &meta) && meta.nlink == 0);
	check_byte(file, 0, 'Q');
	vnode_put(file);
	fd_object_put(fd);
	assert(vfs_lookup("/abs", &alias) == -ENOENT);
	assert(!vfs_remove_path_as("/abs", false, 0, 0));
	assert(!vfs_create_path("/dst", VNODE_DIRECTORY, 0755, &dir));
	assert(!vfs_create_path("/dst/x", VNODE_REGULAR, 0644, &file));
	write_byte(file, 0, 'V');
	assert(!vfs_link_as(root, "hard", file, NULL, 0, 0));
	assert(vfs_rename_file_as("/d/new", "/dst/x", 7, 7) == -EACCES);
	assert(!vfs_rename_file_as("/d/new", "/dst/x", 0, 0));
	assert(file->nlink == 1);
	check_byte(file, 0, 'V');
	vnode_put(file);
	assert(!vfs_rename_file_as("/dst/x", "/dst/a-much-longer-name", 0, 0));
	assert(!vfs_rename_file_as("/d/rel", "/dst/link", 0, 0));
	assert(!vfs_walk_as(dir, "link", 0, 0, false, &file));
	assert(file->type == VNODE_SYMLINK);
	vnode_put(file);
	assert(vfs_rename_file_as("/d", "/dst", 0, 0) == -ENOTEMPTY);
	assert(!vfs_rename_file_as("/d", "/dst/d", 0, 0));
	assert(vfs_rename_file_as("/dst", "/dst/d/cycle", 0, 0) == -EINVAL);
	assert(!vfs_lookup("/dst/d", &file));
	assert(!vfs_lookup_from_as(file, "..", 0, 0, &alias) && alias == dir);
	vnode_put(alias);
	assert(!vfs_create_path("/empty", VNODE_DIRECTORY, 0755, &alias));
	assert(!vfs_rename_file_as("/dst/d", "/empty", 0, 0));
	vnode_put(alias);
	vnode_put(file);
	vnode_put(dir);
	vnode_put(root);
	vnode_put(mount_image());
}

extern uint32_t sfs_crc32(const uint8_t *, size_t);

static void
test_crc32(void)
{
	static uint8_t bytes[2 * BS + 8];
	uint32_t seed = 42;
	for (size_t i = 0; i < sizeof(bytes); i++) {
		seed = seed * 1664525U + 1013904223U;
		bytes[i] = seed >> 24;
	}
	assert(sfs_crc32((const uint8_t *)"123456789", 9) == 0xcbf43926U);
	for (unsigned offset = 0; offset < 8; offset++) {
		const uint8_t *p = bytes + offset;
		uint32_t crc = UINT32_MAX;
		for (unsigned n = 0; n <= 2 * BS; n++) {
			if (n < 128 || (n >= BS - 16 && n <= BS + 16) || n >= 2 * BS - 16)
				assert(sfs_crc32(p, n) == ~crc);
			if (n == 2 * BS)
				break;
			crc ^= p[n];
			for (unsigned bit = 0; bit < 8; bit++)
				crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320U : 0);
		}
	}
}

int
main(int argc, char **argv)
{
	test_crc32();
	if (argc == 2 && !strcmp(argv[1], "--checksums")) {
		assert(fread(clean, BS, BLOCKS, stdin) == BLOCKS);
		assert(clean[0][16] == 1 && clean[0][20] == 1);
		device.block_count = BLOCKS;
		memcpy(disk, clean, sizeof(disk));
		disk[0][0] ^= 1;
		vnode_put(mount_image());
		assert(disk[0][0] != clean[0][0]);
		disk[BLOCKS - 1][0] ^= 1;
		struct vnode *invalid = NULL;
		assert(silliconfs_mount(&device, &invalid) == -EIO && !invalid);
		test_journal();
		test_readahead();
		test_readahead_boundaries();
		test_writeback();
		test_directory_reuse();
		test_directory_batch();
		test_fsync_barriers();
		test_writeback_limits();
		test_move_crash();
		test_extent_tree();
		test_ranges();
		test_trim();
		test_defrag_failure();
		test_links();
		return 0;
	}
	if (argc == 2 && !strcmp(argv[1], "--journal")) {
		assert(fread(clean, BS, BLOCKS, stdin) == BLOCKS);
		test_journal();
		test_readahead();
		test_readahead_boundaries();
		test_writeback();
		test_directory_reuse();
		test_directory_batch();
		test_fsync_barriers();
		test_writeback_limits();
		test_journal_errors();
		test_extent();
		test_extent_tree();
		test_ranges();
		test_trim();
		test_defrag_failure();
		test_tree_pressure();
		test_move_crash();
		test_sparse();
		test_links();
		return 0;
	}
	assert(fread(clean, BS, LEGACY_BLOCKS, stdin) == LEGACY_BLOCKS);
	if (argc == 2 && !strcmp(argv[1], "--directory")) {
		test_directory_blocks();
		return 0;
	}
	test_sparse();
	test_truncate();
	test_enospc();
	test_orphan();
	test_recovery_restart();
	test_rename();
	test_barrier();
	test_next_fit();
	test_cache();
	test_cache_pressure();
	test_directory_cursor();
	puts("SilliconFS tests passed");
	return 0;
}
