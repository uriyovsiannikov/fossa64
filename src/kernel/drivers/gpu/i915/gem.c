#include <string.h>
#include <linux/kernel.h>
#include "abi/drm.h"
#include "kernel/drm.h"
#include "kernel/errno.h"
#include "kernel/heap.h"
#include "kernel/framebuffer_device.h"
#include "kernel/i915.h"
#include "kernel/shm.h"
#include "kernel/vfs.h"
#include "kernel/process.h"
#include "kernel/tty.h"
#include "kernel/vmm.h"

#define EVENT_COUNT 16U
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
	struct shm_object *fb;
	uint32_t fb_serial, pitch;
	struct drm_event_vblank events[EVENT_COUNT];
	unsigned head, count;
	bool pending, waiting, lost;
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

/* One linear shadow framebuffer per open description. Registration owns a
 * reference separate from both the GEM handle and userspace mappings. */
static int
add_framebuffer(struct drm_file *file, struct drm_mode_fb_cmd2 *cmd)
{
	struct os_framebuffer_info info;
	if (!framebuffer_device_info(&info) || info.bits_per_pixel != 32 ||
	    info.red_mask_shift != 16 || info.green_mask_shift != 8 || info.blue_mask_shift ||
	    info.red_mask_size != 8 || info.green_mask_size != 8 || info.blue_mask_size != 8)
		return -EOPNOTSUPP;
	if (cmd->width != info.width || cmd->height != info.height ||
	    cmd->pixel_format != DRM_FORMAT_XRGB8888 || cmd->flags ||
	    !cmd->handles[0] || cmd->offsets[0] || cmd->modifier[0] ||
	    cmd->pitches[0] % 4 || cmd->pitches[0] / 4 < cmd->width)
		return -EINVAL;
	for (unsigned i = 1; i < 4; i++)
		if (cmd->handles[i] || cmd->offsets[i] || cmd->pitches[i] || cmd->modifier[i])
			return -EINVAL;

	uint64_t flags = spinlock_lock_irqsave(&file->lock);
	int error = -ENOENT;
	for (unsigned i = 0; i < MAX_HANDLES; i++) {
		struct dumb_buffer *b = &file->buffers[i];
		if (b->handle != cmd->handles[0])
			continue;
		if (file->fb || file->fb_serial == UINT32_MAX)
			error = -ENOSPC;
		else if ((uint64_t)cmd->pitches[0] * cmd->height > b->size)
			error = -EINVAL;
		else if (!shm_object_retain(b->pages))
			error = -EOVERFLOW;
		else {
			file->fb = b->pages;
			file->pitch = cmd->pitches[0];
			cmd->fb_id = ++file->fb_serial;
			error = 0;
		}
		break;
	}
	spinlock_unlock_irqrestore(&file->lock, flags);
	return error;
}

static int
remove_framebuffer(struct drm_file *file, uint32_t id)
{
	uint64_t flags = spinlock_lock_irqsave(&file->lock);
	struct shm_object *drop = NULL;
	if (file->pending) {
		spinlock_unlock_irqrestore(&file->lock, flags);
		return -EBUSY;
	}
	if (file->fb_serial == id) {
		drop = file->fb;
		file->fb = NULL;
	}
	spinlock_unlock_irqrestore(&file->lock, flags);
	if (!drop)
		return -ENOENT;
	(void)i915_flip_leave(drop);
	shm_object_release(drop);
	return 0;
}

uint32_t
drm_framebuffer_id(struct fd_object *fd)
{
	struct drm_file *file = fd->context;
	uint64_t flags = spinlock_lock_irqsave(&file->lock);
	uint32_t id = file->fb ? file->fb_serial : 0;
	spinlock_unlock_irqrestore(&file->lock, flags);
	return id;
}

_Static_assert(sizeof(struct os_drm_cursor) == 24, "cursor ABI");
int
drm_cursor(struct fd_object *fd, const struct os_drm_cursor *cmd, const uint32_t *pixels)
{
	if (!tty_console_graphics_owned(process_current_pid()))
		return -EPERM;
	struct drm_file *file = fd->context;
	uint64_t flags = spinlock_lock_irqsave(&file->lock);
	struct shm_object *object = file->fb;
	if (!object || file->fb_serial != cmd->fb_id || !shm_object_retain(object))
		object = NULL;
	spinlock_unlock_irqrestore(&file->lock, flags);
	if (!object)
		return -ENOENT;
	int result = i915_cursor_update(object, cmd, pixels);
	shm_object_release(object);
	return result;
}

static int
present_clips(struct fd_object *fd, uint32_t id, const struct drm_clip_rect *clips,
    uint32_t count, const struct os_drm_compose *plan)
{
	if (count > OS_FB_MAX_DAMAGE || (count && !clips))
		return -EINVAL;
	struct os_framebuffer_present req = { .count = count };
	if (!count) {
		struct os_framebuffer_info info;
		if (!framebuffer_device_info(&info))
			return -ENODEV;
		req.count = 1;
		req.damage[0] = (struct os_framebuffer_damage){0, 0, info.width, info.height};
	}
	for (unsigned i = 0; i < count; i++) {
		const struct drm_clip_rect *r = &clips[i];
		if (r->x1 >= r->x2 || r->y1 >= r->y2)
			return -EINVAL;
		req.damage[i] = (struct os_framebuffer_damage){
			r->x1, r->y1, r->x2 - r->x1, r->y2 - r->y1
		};
	}
	struct drm_file *file = fd->context;
	uint64_t flags = spinlock_lock_irqsave(&file->lock);
	struct shm_object *object = file->fb;
	if (!object || file->fb_serial != id || !shm_object_retain(object))
		object = NULL;
	req.pitch = file->pitch;
	spinlock_unlock_irqrestore(&file->lock, flags);
	if (!object)
		return -ENOENT;
	int error = plan ? i915_compose(object, &req, plan) :
	    framebuffer_device_present_object(&req, object);
	shm_object_release(object);
	return error;
}

int
drm_dirty_framebuffer(struct fd_object *fd, uint32_t id,
    const struct drm_clip_rect *clips, uint32_t count)
{
	return present_clips(fd, id, clips, count, NULL);
}

_Static_assert(__builtin_offsetof(struct os_drm_compose, moves) == 0x3f4 &&
    sizeof(struct os_drm_compose) == 0x3fc && OS_FB_MAX_DAMAGE == 64, "compose ABI");
int
drm_compose(struct fd_object *fd, const struct os_drm_compose *plan)
{
	if (!tty_console_graphics_owned(process_current_pid()))
		return -EPERM;
	if (!plan || !plan->damage_count)
		return -EINVAL;
	return present_clips(fd, plan->fb_id, plan->damage, plan->damage_count, plan);
}

_Static_assert(sizeof(struct drm_mode_crtc_page_flip) == 24, "PAGE_FLIP ABI");
_Static_assert(sizeof(struct drm_event_vblank) == 32, "DRM event ABI");

/* One outstanding next-vblank subscription for the single console.
 * Always acquire the subscription lock before the file lock. Final
 * close detaches the pointer under the same lock as IRQ delivery. */
static struct spinlock subscription_lock;
static struct drm_file *subscriber;
static uint64_t cookie;

static int
queue_vblank(struct drm_file *file, const union drm_wait_vblank *arg)
{
	if (arg->request.type != (_DRM_VBLANK_RELATIVE | _DRM_VBLANK_EVENT) ||
	    arg->request.sequence != 1)
		return -EOPNOTSUPP;
	if (!tty_console_graphics_owned(process_current_pid()))
		return -EACCES;
	uint64_t flags = spinlock_lock_irqsave(&subscription_lock);
	uint64_t inner = spinlock_lock_irqsave(&file->lock);
	bool running;
	(void)i915_vblank_count(&running);
	int error = 0;
	if (!running)
		error = -EOPNOTSUPP;
	else if (subscriber || file->pending || file->count == EVENT_COUNT || file->lost)
		error = -EBUSY;
	else {
		cookie = arg->request.signal;
		subscriber = file;
		file->waiting = true;
	}
	spinlock_unlock_irqrestore(&file->lock, inner);
	spinlock_unlock_irqrestore(&subscription_lock, flags);
	return error;
}

void
drm_vblank_signal(bool valid, uint32_t sequence, uint64_t ns)
{
	uint64_t flags = spinlock_lock_irqsave(&subscription_lock);
	struct drm_file *file = subscriber;
	if (file) {
		uint64_t inner = spinlock_lock_irqsave(&file->lock);
		if (valid) {
			unsigned tail = (file->head + file->count) % EVENT_COUNT;
			file->events[tail] = (struct drm_event_vblank){
				.base = {DRM_EVENT_VBLANK, sizeof(struct drm_event_vblank)},
				.user_data = cookie, .crtc_id = DRM_PIPE_A,
				.tv_sec = ns / 1000000000ULL, .tv_usec = ns % 1000000000ULL / 1000,
				.sequence = sequence
			};
			file->count++;
		} else {
			file->lost = true;
		}
		file->waiting = false;
		subscriber = NULL;
		spinlock_unlock_irqrestore(&file->lock, inner);
	}
	spinlock_unlock_irqrestore(&subscription_lock, flags);
	if (file)
		fd_readiness_wake();
}

static int
page_flip(struct drm_file *file, const struct drm_mode_crtc_page_flip *cmd)
{
	if (cmd->reserved || (cmd->flags & ~DRM_MODE_PAGE_FLIP_EVENT))
		return -EINVAL;
	if (cmd->crtc_id != DRM_PIPE_A)
		return -ENOENT;
	if (!tty_console_graphics_owned(process_current_pid()))
		return -EACCES;

	/* Reserve event space before changing the display. Never hold the
	 * file lock over cache flushes or a wait for the display latch. */
	bool notify = cmd->flags & DRM_MODE_PAGE_FLIP_EVENT;
	uint64_t flags = spinlock_lock_irqsave(&file->lock);
	struct shm_object *object = file->fb;
	uint32_t pitch = file->pitch;
	int error = 0;
	if (!object || cmd->fb_id != file->fb_serial)
		error = -ENOENT;
	else if (file->pending || (notify && file->count + file->waiting >= EVENT_COUNT))
		error = -EBUSY;
	else if (!shm_object_retain(object))
		error = -EOVERFLOW;
	else
		file->pending = true;
	spinlock_unlock_irqrestore(&file->lock, flags);
	if (error)
		return error;

	uint32_t sequence;
	uint64_t ns;
	error = i915_page_flip(object, pitch, &sequence, &ns);
	shm_object_release(object);
	flags = spinlock_lock_irqsave(&file->lock);
	file->pending = false;
	if (!error && notify) {
		unsigned tail = (file->head + file->count) % EVENT_COUNT;
		file->events[tail] = (struct drm_event_vblank){
			.base = {DRM_EVENT_FLIP_COMPLETE, sizeof(struct drm_event_vblank)},
			.user_data = cmd->user_data, .crtc_id = cmd->crtc_id,
			.tv_sec = ns / 1000000000ULL, .tv_usec = ns % 1000000000ULL / 1000,
			.sequence = sequence
		};
		file->count++;
	}
	spinlock_unlock_irqrestore(&file->lock, flags);
	if (!error && notify)
		fd_readiness_wake();
	return error;
}

static uint32_t
card_poll(void *context, uint32_t events)
{
	struct drm_file *file = context;
	uint64_t flags = spinlock_lock_irqsave(&file->lock);
	uint32_t ready = file->count ? events & FD_POLL_READ : 0;
	if (file->lost)
		ready |= events & (FD_POLL_READ | FD_POLL_ERROR);
	spinlock_unlock_irqrestore(&file->lock, flags);
	return ready;
}

static int
card_read(void *context, uint64_t offset, void *buffer, size_t length, size_t *amount)
{
	(void)offset;
	struct drm_file *file = context;
	const size_t size = sizeof(file->events[0]);
	*amount = 0;
	if (!length)
		return 0;
	if (length < size)
		return -EINVAL;
	uint64_t flags = spinlock_lock_irqsave(&file->lock);
	if (!file->count && file->lost) {
		file->lost = false;
		spinlock_unlock_irqrestore(&file->lock, flags);
		return -EIO;
	}
	while (file->count && length - *amount >= size) {
		memcpy((uint8_t *)buffer + *amount, &file->events[file->head], size);
		file->head = (file->head + 1) % EVENT_COUNT;
		file->count--;
		*amount += size;
	}
	spinlock_unlock_irqrestore(&file->lock, flags);
	return *amount ? 0 : -EAGAIN;
}

static int
card_ioctl(void *context, uint64_t request, void *arg)
{
	switch (request) {
	case DRM_IOCTL_WAIT_VBLANK:
		return queue_vblank(context, arg);
	case DRM_IOCTL_MODE_PAGE_FLIP:
		return page_flip(context, arg);
	case DRM_IOCTL_MODE_ADDFB2:
		return add_framebuffer(context, arg);
	case DRM_IOCTL_MODE_RMFB:
		return remove_framebuffer(context, *(uint32_t *)arg);
	case DRM_IOCTL_GET_CAP: {
		struct drm_get_cap *cap = arg;
		if (cap->capability != DRM_CAP_DUMB_BUFFER &&
		    cap->capability != DRM_CAP_TIMESTAMP_MONOTONIC &&
		    cap->capability != DRM_CAP_CRTC_IN_VBLANK_EVENT)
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
	uint64_t flags = spinlock_lock_irqsave(&subscription_lock);
	if (subscriber == file)
		subscriber = NULL;
	spinlock_unlock_irqrestore(&subscription_lock, flags);
	for (unsigned i = 0; i < MAX_HANDLES; i++)
		if (file->buffers[i].pages)
			shm_object_release(file->buffers[i].pages);
	if (file->fb) {
		(void)i915_flip_leave(file->fb);
		shm_object_release(file->fb);
	}
	kheap_free(file);
}

static int
card_stat(void *context, struct fd_metadata *out)
{
	*out = ((struct drm_file *)context)->stat;
	return 0;
}

static const struct fd_operations card_ops = {
	.read = card_read, .poll = card_poll,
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
	file->fb_serial = 16; /* lower IDs reserved for display objects */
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
