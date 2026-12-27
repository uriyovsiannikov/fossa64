#include <string.h>
#include <linux/kernel.h>
#include "abi/drm.h"
#include "kernel/drm.h"
#include "kernel/errno.h"
#include "kernel/heap.h"
#include "kernel/i915.h"
#include "kernel/shm.h"
#include "kernel/vfs.h"
#include "kernel/vmm.h"

#define MAX_HANDLES 16U
#define MAX_BUFFER (32ULL << 20)
#define MAX_OPEN_BYTES (64ULL << 20)

struct dumb_buffer {
	struct shm_object *pages;
	uint64_t size, offset;
	uint32_t handle;
};

/* dup and fork share this open description. Each live handle owns one
 * reference, independent of any mappings installed in process VM spaces. */
struct drm_file {
	struct fd_metadata stat;
	struct spinlock lock;
	struct dumb_buffer buffers[MAX_HANDLES];
	uint64_t bytes;
	uint32_t serial;
};

bool
drm_card_available(void)
{
	const struct i915_snapshot *s = i915_boot_snapshot();
	return s && s->width && s->height && s->pitch >= 4ULL * s->width &&
	    s->verified_pages * SHM_PAGE_SIZE >= (uint64_t)s->height * s->pitch;
}

/* The drm-kmod core dispatches through these two driver callbacks. */
struct drm_device;
struct drm_driver {
	int (*dumb_create)(struct drm_file *, struct drm_device *,
	    struct drm_mode_create_dumb *);
	int (*dumb_map_offset)(struct drm_file *, struct drm_device *, u32, u64 *);
};
struct drm_device {
	const struct drm_driver *driver;
};

static int
i915_gem_dumb_create(struct drm_file *file, struct drm_device *dev,
    struct drm_mode_create_dumb *req)
{
	(void)dev;
	if (req->flags || req->bpp != 32 ||
	    req->width > 8192 || req->height > 8192)
		return -EINVAL;
	uint32_t pitch = (req->width * 4U + 63U) & ~63U;
	uint64_t size = ((uint64_t)pitch * req->height + SHM_PAGE_SIZE - 1) &
	    ~(SHM_PAGE_SIZE - 1);
	if (size > MAX_BUFFER)
		return -EINVAL;

	/* Reserve space before allocating pages outside the spinlock. */
	uint64_t flags = spinlock_lock_irqsave(&file->lock);
	struct dumb_buffer *slot = NULL;
	for (unsigned i = 0; i < MAX_HANDLES; i++)
		if (!file->buffers[i].size) {
			slot = &file->buffers[i];
			break;
		}
	if (!slot || file->bytes + size > MAX_OPEN_BYTES || file->serial == UINT32_MAX) {
		spinlock_unlock_irqrestore(&file->lock, flags);
		return -ENOSPC;
	}
	slot->size = size;
	file->bytes += size;
	uint32_t handle = ++file->serial;
	spinlock_unlock_irqrestore(&file->lock, flags);

	struct shm_object *pages;
	bool ok = shm_object_create(size / SHM_PAGE_SIZE, &pages);
	flags = spinlock_lock_irqsave(&file->lock);
	if (ok) {
		slot->pages = pages;
		slot->handle = handle;
		req->handle = handle;
		req->size = size;
		req->pitch = pitch;
	} else {
		slot->size = 0;
		file->bytes -= size;
	}
	spinlock_unlock_irqrestore(&file->lock, flags);
	return ok ? 0 : -ENOMEM;
}

static int
handle_op(struct drm_file *file, uint32_t handle, uint64_t *offset)
{
	if (!handle)
		return -ENOENT;
	uint64_t flags = spinlock_lock_irqsave(&file->lock);
	struct shm_object *drop = NULL;
	int error = -ENOENT;
	for (unsigned i = 0; i < MAX_HANDLES; i++) {
		struct dumb_buffer *b = &file->buffers[i];
		if (b->handle != handle)
			continue;
		if (offset) {
			/* File-local mmap cookies never identify physical pages. */
			b->offset = handle * MAX_BUFFER;
			*offset = b->offset;
		} else {
			drop = b->pages;
			file->bytes -= b->size;
			*b = (struct dumb_buffer){0};
		}
		error = 0;
		break;
	}
	spinlock_unlock_irqrestore(&file->lock, flags);
	if (drop)
		shm_object_release(drop);
	return error;
}

static int
drm_gem_dumb_map_offset(struct drm_file *file, struct drm_device *dev,
    u32 handle, u64 *offset)
{
	(void)dev;
	return handle_op(file, handle, offset);
}

static int
drm_gem_handle_delete(struct drm_file *file, u32 handle)
{
	return handle_op(file, handle, NULL);
}

static const struct drm_driver i915_driver = {
	.dumb_create = i915_gem_dumb_create,
};
static struct drm_device card = { .driver = &i915_driver };

#define PAGE_ALIGN(n) (((n) + 4095U) & ~4095U)
#include "upstream/drivers/gpu/drm/drm_dumb_buffers.c.inc"
#undef PAGE_ALIGN

static int
card_ioctl(void *context, uint64_t request, void *arg)
{
	switch (request) {
	case DRM_IOCTL_GET_CAP: {
		struct drm_get_cap *cap = arg;
		if (cap->capability != DRM_CAP_DUMB_BUFFER)
			return -EINVAL;
		cap->value = 1;
		return 0;
	}
	case DRM_IOCTL_MODE_CREATE_DUMB:
		return drm_mode_create_dumb_ioctl(&card, arg, context);
	case DRM_IOCTL_MODE_MAP_DUMB: {
		struct drm_mode_map_dumb *map = arg;
		return map->pad ? -EINVAL : drm_mode_mmap_dumb_ioctl(&card, arg, context);
	}
	case DRM_IOCTL_MODE_DESTROY_DUMB:
		return drm_mode_destroy_dumb_ioctl(&card, arg, context);
	case DRM_IOCTL_GEM_CLOSE:
	case 0x40086409U: /* Linux _IOW */
		return drm_gem_handle_delete(context, ((struct drm_gem_close *)arg)->handle);
	default:
		return -ENOTTY;
	}
}

int
drm_card_view(struct fd_object *fd, uint64_t size, uint64_t prot,
    uint64_t offset, struct shm_object **out)
{
	*out = NULL;
	if (!drm_card_is_object(fd) || !offset)
		return -EINVAL;
	if (prot != (VMM_PROT_READ | VMM_PROT_WRITE))
		return -EACCES;
	struct drm_file *file = fd->context;
	uint64_t flags = spinlock_lock_irqsave(&file->lock);
	for (unsigned i = 0; i < MAX_HANDLES; i++) {
		struct dumb_buffer *b = &file->buffers[i];
		if (offset == b->offset && size == b->size && shm_object_retain(b->pages)) {
			*out = b->pages;
			break;
		}
	}
	spinlock_unlock_irqrestore(&file->lock, flags);
	return *out ? 0 : -EINVAL;
}

static void
card_close(void *context)
{
	struct drm_file *file = context;
	for (unsigned i = 0; i < MAX_HANDLES; i++)
		if (file->buffers[i].pages)
			shm_object_release(file->buffers[i].pages);
	kheap_free(file);
}

static int
card_stat(void *context, struct fd_metadata *out)
{
	*out = ((struct drm_file *)context)->stat;
	return 0;
}

static const struct fd_operations card_ops = {
	.stat = card_stat, .close = card_close, .ioctl = card_ioctl
};

bool
drm_card_is_object(const struct fd_object *fd)
{
	return fd && fd->operations == &card_ops;
}

int
drm_card_open(struct vnode *node, uint32_t flags, struct fd_object **out)
{
	if ((flags & OS_O_ACCMODE) != OS_O_RDWR)
		return -EACCES;
	struct drm_file *file = kheap_alloc(sizeof(*file));
	if (!file)
		return -ENOMEM;
	memset(file, 0, sizeof(*file));
	file->stat = (struct fd_metadata){
		.inode = node->inode, .mode = node->mode, .type = node->type,
		.uid = node->uid, .gid = node->gid
	};
	*out = fd_object_create(&card_ops, file);
	if (!*out) {
		kheap_free(file);
		return -ENOMEM;
	}
	return 0;
}
