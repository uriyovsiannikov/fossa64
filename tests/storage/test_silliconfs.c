// Exercise the real vnode operations against a disposable mkfs image.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/errno.h"
#include "kernel/heap.h"
#include "kernel/log.h"
#include "kernel/silliconfs.h"

#define BS SILLICONFS_BLOCK_SIZE
#define BLOCKS 16
static unsigned char disk[BLOCKS][BS], clean[BLOCKS][BS];
static int fail_block = -1;

void *kheap_alloc(size_t n) { return malloc(n); }
bool kheap_free(void *p) { free(p); return true; }
bool vnode_get(struct vnode *v) { v->references++; return true; }
void vnode_put(struct vnode *v)
{
	if (v && --v->references == 0)
		v->operations->destroy(v);
}
void klog(const char *s) { fputs(s, stderr); }
_Noreturn void kernel_halt(void) { abort(); }

static int
read_block(void *ctx, uint32_t b, void *p)
{
	(void)ctx;
	assert(b < BLOCKS);
	memcpy(p, disk[b], BS);
	return 0;
}

static int
write_block(void *ctx, uint32_t b, const void *p)
{
	(void)ctx;
	assert(b < BLOCKS);
	if ((int)b == fail_block)
		return -EIO;
	memcpy(disk[b], p, BS);
	return 0;
}

static const struct silliconfs_device device = {
	.block_count = BLOCKS, .read_block = read_block, .write_block = write_block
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
	write_byte(file, 1036 * BS, 'x');
	check_byte(file, 12 * BS, 0);
	check_byte(file, 1036 * BS, 'x');
	vnode_put(file);
	vnode_put(root);
	vnode_put(mount_image());
}

int
main(void)
{
	assert(fread(clean, 1, sizeof(clean), stdin) == sizeof(clean));
	test_sparse();
	puts("SilliconFS tests passed");
	return 0;
}
