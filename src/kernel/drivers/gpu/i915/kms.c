// SPDX-License-Identifier: BSD-2-Clause
/* Read-only KMS view of the firmware route verified during the boot probe. */
#include "abi/drm.h"
#include "kernel/drm.h"
#include "kernel/errno.h"
#include "kernel/i915.h"

enum { PIPE_A = DRM_PIPE_A, DDI_A = 2, EDP_1 = 3 };

#define CHECK_LAYOUT(cmd, type) _Static_assert(sizeof(struct type) == \
    (((cmd) >> 16) & 0x1fff), #type " ioctl size")
CHECK_LAYOUT(DRM_IOCTL_MODE_GETRESOURCES, drm_mode_card_res);
CHECK_LAYOUT(DRM_IOCTL_MODE_GETCONNECTOR, drm_mode_get_connector);
CHECK_LAYOUT(DRM_IOCTL_MODE_GETENCODER, drm_mode_get_encoder);
CHECK_LAYOUT(DRM_IOCTL_MODE_GETCRTC, drm_mode_crtc);
CHECK_LAYOUT(DRM_IOCTL_MODE_ADDFB2, drm_mode_fb_cmd2);
CHECK_LAYOUT(DRM_IOCTL_MODE_DIRTYFB, drm_mode_fb_dirty_cmd);

static char *
decimal(char *p, uint16_t n)
{
	if (n >= 10)
		p = decimal(p, n / 10);
	*p++ = '0' + n % 10;
	return p;
}

static struct drm_mode_modeinfo
mode_info(const struct i915_mode *m)
{
	struct drm_mode_modeinfo mode = {
		.clock = m->clock_khz,
		.hdisplay = m->h.active, .hsync_start = m->h.sync_start,
		.hsync_end = m->h.sync_end, .htotal = m->h.total,
		.vdisplay = m->v.active, .vsync_start = m->v.sync_start,
		.vsync_end = m->v.sync_end, .vtotal = m->v.total,
		.vrefresh = (m->millihz + 500) / 1000,
		.flags = (m->h.positive ? DRM_MODE_FLAG_PHSYNC : DRM_MODE_FLAG_NHSYNC) |
		    (m->v.positive ? DRM_MODE_FLAG_PVSYNC : DRM_MODE_FLAG_NVSYNC),
		.type = DRM_MODE_TYPE_DRIVER | (m->preferred ? DRM_MODE_TYPE_PREFERRED : 0)
	};
	char *p = decimal(mode.name, mode.hdisplay);
	*p++ = 'x';
	*decimal(p, mode.vdisplay) = 0;
	return mode;
}

/* First call returns counts. On a subsequent call write at most one
 * element per array, regardless of the capacity supplied by the caller. */
static bool
put_id(drm_copyout_fn copy, uint32_t capacity, uint64_t address, uint32_t id)
{
	return !capacity || !id || copy(address, &id, sizeof(id));
}

int
drm_mode_query(struct fd_object *fd, uint64_t request, void *arg, drm_copyout_fn copy)
{
	const struct i915_snapshot *s = i915_boot_snapshot();
	const struct i915_mode *active = NULL;
	unsigned index = s->link.edid_index;
	if (s->refresh_millihz && index && index <= s->panel.count && index <= I915_MAX_MODES) {
		const struct i915_mode *m = &s->panel.modes[index - 1];
		if (m->h.active == s->width && m->v.active == s->height &&
		    m->millihz == s->refresh_millihz)
			active = m;
	}

	if (request == DRM_IOCTL_MODE_GETRESOURCES) {
		struct drm_mode_card_res *r = arg;
		uint32_t fb = drm_framebuffer_id(fd);
		if (!put_id(copy, r->count_fbs, r->fb_id_ptr, fb))
			return -EFAULT;
		if (active && (!put_id(copy, r->count_crtcs, r->crtc_id_ptr, PIPE_A) ||
		    !put_id(copy, r->count_encoders, r->encoder_id_ptr, DDI_A) ||
		    !put_id(copy, r->count_connectors, r->connector_id_ptr, EDP_1)))
			return -EFAULT;
		r->count_fbs = !!fb;
		r->count_crtcs = r->count_encoders = r->count_connectors = !!active;
		r->min_width = r->max_width = s->width;
		r->min_height = r->max_height = s->height;
		return 0;
	}
	if (!active)
		return -ENOENT;
	switch (request) {
	case DRM_IOCTL_MODE_GETCONNECTOR: {
		struct drm_mode_get_connector *c = arg;
		if (c->connector_id != EDP_1)
			return -ENOENT;
		if (c->pad)
			return -EINVAL;
		struct drm_mode_modeinfo mode = mode_info(active);
		if (!put_id(copy, c->count_encoders, c->encoders_ptr, DDI_A) ||
		    (c->count_modes && !copy(c->modes_ptr, &mode, sizeof(mode))))
			return -EFAULT;
		c->count_modes = c->count_encoders = 1;
		c->count_props = 0;
		c->encoder_id = DDI_A;
		c->connector_type = DRM_MODE_CONNECTOR_eDP;
		c->connector_type_id = 1;
		c->connection = 1; /* connected */
		c->mm_width = c->mm_height = 0;
		c->subpixel = 1; /* unknown */
		return 0;
	}
	case DRM_IOCTL_MODE_GETENCODER: {
		struct drm_mode_get_encoder *e = arg;
		if (e->encoder_id != DDI_A)
			return -ENOENT;
		*e = (struct drm_mode_get_encoder){
			.encoder_id = DDI_A, .encoder_type = DRM_MODE_ENCODER_TMDS,
			.crtc_id = PIPE_A, .possible_crtcs = 1, .possible_clones = 1
		};
		return 0;
	}
	case DRM_IOCTL_MODE_GETCRTC: {
		struct drm_mode_crtc *c = arg;
		if (c->crtc_id != PIPE_A)
			return -ENOENT;
		/* The firmware surface has no userspace framebuffer ID. */
		*c = (struct drm_mode_crtc){
			.crtc_id = PIPE_A, .mode_valid = 1, .mode = mode_info(active)
		};
		return 0;
	}
	default:
		return -ENOTTY;
	}
}
