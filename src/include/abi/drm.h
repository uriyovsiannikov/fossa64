#ifndef OS_ABI_DRM_H
#define OS_ABI_DRM_H

#include <stdint.h>

/* FreeBSD drm-kmod 1d7e0340741b8634b7348c66e16d6aedf3c64060
 * include/uapi/drm/{drm.h,drm_mode.h}, with native fixed-width types. */
/*
 * Header for the Direct Rendering Manager
 *
 * Author: Rickard E. (Rik) Faith <faith@valinux.com>
 *
 * Acknowledgments:
 * Dec 1999, Richard Henderson <rth@twiddle.net>, move to generic cmpxchg.
 */

/*
 * Copyright 1999 Precision Insight, Inc., Cedar Park, Texas.
 * Copyright 2000 VA Linux Systems, Inc., Sunnyvale, California.
 * All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * VA LINUX SYSTEMS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 */

struct drm_gem_close {
	/** Handle of the object to be closed. */
	uint32_t handle;
	uint32_t pad;
};

struct drm_get_cap {
	uint64_t capability;
	uint64_t value;
};

/*
 * Copyright (c) 2007 Dave Airlie <airlied@linux.ie>
 * Copyright (c) 2007 Jakob Bornecrantz <wallbraker@gmail.com>
 * Copyright (c) 2008 Red Hat Inc.
 * Copyright (c) 2007-2008 Tungsten Graphics, Inc., Cedar Park, TX., USA
 * Copyright (c) 2007-2008 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

struct drm_mode_create_dumb {
	uint32_t height;
	uint32_t width;
	uint32_t bpp;
	uint32_t flags;

	uint32_t handle;
	uint32_t pitch;
	uint64_t size;
};

struct drm_mode_map_dumb {
	/** Handle for the object being mapped. */
	uint32_t handle;
	uint32_t pad;
	/**
	 * Fake offset to use for subsequent mmap call
	 *
	 * This is a fixed-size type for 32/64 compatibility.
	 */
	uint64_t offset;
};

struct drm_mode_destroy_dumb {
	uint32_t handle;
};

#define DRM_CAP_DUMB_BUFFER 1U

/* x86-64 BSD ioctl encoding. Linux reverses the write-only direction. */
#define DRM_IOCTL_GEM_CLOSE 0x80086409U
#define DRM_IOCTL_GET_CAP 0xc010640cU
#define DRM_IOCTL_MODE_CREATE_DUMB 0xc02064b2U
#define DRM_IOCTL_MODE_MAP_DUMB 0xc01064b3U
#define DRM_IOCTL_MODE_DESTROY_DUMB 0xc00464b4U

#define DRM_DISPLAY_MODE_LEN 32
#define DRM_MODE_TYPE_PREFERRED (1U << 3)
#define DRM_MODE_TYPE_DRIVER (1U << 6)
#define DRM_MODE_FLAG_PHSYNC 1U
#define DRM_MODE_FLAG_NHSYNC 2U
#define DRM_MODE_FLAG_PVSYNC 4U
#define DRM_MODE_FLAG_NVSYNC 8U
#define DRM_MODE_ENCODER_TMDS 2U
#define DRM_MODE_CONNECTOR_eDP 14U
#define DRM_FORMAT_XRGB8888 0x34325258U

struct drm_clip_rect {
	unsigned short x1;
	unsigned short y1;
	unsigned short x2;
	unsigned short y2;
};

/* Signed top-left coordinates. SET copies 64x64 premultiplied ARGB
 * pixels synchronously. MOVE and HIDE have no pixel payload. */
#define OS_DRM_CURSOR 0x40186442U
enum { OS_CURSOR_HIDE, OS_CURSOR_SET, OS_CURSOR_MOVE };
struct os_drm_cursor {
	uint32_t fb_id, op;
	int32_t x, y;
	uint64_t pixels;
};

/* OpenSillicon private, synchronous XRGB8888 presentation. The first
 * fills boxes use color, the rest read the dumb FB. Boxes partition the
 * entire output, including unchanged areas needed to replay old damage.
 * With count=fills=0 all pixels are in the FB. Success always means
 * the target plane latched, including for partial damage.
 * On failure materialize the fills and resubmit a complete ordinary FB. */
#define OS_DRM_COMPOSE 0x43f46440U
/* MOVE extends the original prefix. After fills, the next moves boxes
 * may read the previous front at (x-dx,y-dy). The FB must still contain
 * these pixels for fallback when presentation history is unavailable. */
#define OS_DRM_MOVE 0x43fc6441U
#define OS_DRM_BOXES 60U
struct os_drm_compose {
	uint32_t fb_id, color, fills, count, damage_count;
	struct drm_clip_rect boxes[OS_DRM_BOXES], damage[64];
	uint32_t moves;
	int16_t dx, dy;
};

struct drm_mode_fb_cmd2 {
	uint32_t fb_id;
	uint32_t width;
	uint32_t height;
	uint32_t pixel_format;
	uint32_t flags;
	uint32_t handles[4];
	uint32_t pitches[4];
	uint32_t offsets[4];
	uint64_t modifier[4];
};

struct drm_mode_fb_dirty_cmd {
	uint32_t fb_id;
	uint32_t flags;
	uint32_t color;
	uint32_t num_clips;
	uint64_t clips_ptr;
};

struct drm_mode_modeinfo {
	uint32_t clock;
	uint16_t hdisplay;
	uint16_t hsync_start;
	uint16_t hsync_end;
	uint16_t htotal;
	uint16_t hskew;
	uint16_t vdisplay;
	uint16_t vsync_start;
	uint16_t vsync_end;
	uint16_t vtotal;
	uint16_t vscan;
	uint32_t vrefresh;
	uint32_t flags;
	uint32_t type;
	char name[DRM_DISPLAY_MODE_LEN];
};

struct drm_mode_card_res {
	uint64_t fb_id_ptr;
	uint64_t crtc_id_ptr;
	uint64_t connector_id_ptr;
	uint64_t encoder_id_ptr;
	uint32_t count_fbs;
	uint32_t count_crtcs;
	uint32_t count_connectors;
	uint32_t count_encoders;
	uint32_t min_width;
	uint32_t max_width;
	uint32_t min_height;
	uint32_t max_height;
};

struct drm_mode_crtc {
	uint64_t set_connectors_ptr;
	uint32_t count_connectors;
	uint32_t crtc_id;
	uint32_t fb_id;
	uint32_t x;
	uint32_t y;
	uint32_t gamma_size;
	uint32_t mode_valid;
	struct drm_mode_modeinfo mode;
};

struct drm_mode_get_encoder {
	uint32_t encoder_id;
	uint32_t encoder_type;
	uint32_t crtc_id;
	uint32_t possible_crtcs;
	uint32_t possible_clones;
};

struct drm_mode_get_connector {
	uint64_t encoders_ptr;
	uint64_t modes_ptr;
	uint64_t props_ptr;
	uint64_t prop_values_ptr;
	uint32_t count_modes;
	uint32_t count_props;
	uint32_t count_encoders;
	uint32_t encoder_id;
	uint32_t connector_id;
	uint32_t connector_type;
	uint32_t connector_type_id;
	uint32_t connection;
	uint32_t mm_width;
	uint32_t mm_height;
	uint32_t subpixel;
	uint32_t pad;
};

#define DRM_IOCTL_MODE_GETRESOURCES 0xc04064a0U
#define DRM_IOCTL_MODE_GETCRTC 0xc06864a1U
#define DRM_IOCTL_MODE_GETENCODER 0xc01464a6U
#define DRM_IOCTL_MODE_GETCONNECTOR 0xc05064a7U
#define DRM_IOCTL_MODE_RMFB 0xc00464afU
#define DRM_IOCTL_MODE_DIRTYFB 0xc01864b1U
#define DRM_IOCTL_MODE_ADDFB2 0xc06864b8U

#define DRM_CAP_TIMESTAMP_MONOTONIC 0x06U
#define DRM_CAP_CRTC_IN_VBLANK_EVENT 0x12U
#define DRM_MODE_PAGE_FLIP_EVENT 0x01U
#define DRM_IOCTL_WAIT_VBLANK 0xc018643aU
#define _DRM_VBLANK_RELATIVE 0x01U
#define _DRM_VBLANK_EVENT 0x04000000U
#define DRM_EVENT_VBLANK 0x01U

struct drm_wait_vblank_request {
	uint32_t type, sequence;
	uint64_t signal;
};
struct drm_wait_vblank_reply {
	uint32_t type, sequence;
	int64_t tval_sec, tval_usec;
};
union drm_wait_vblank {
	struct drm_wait_vblank_request request;
	struct drm_wait_vblank_reply reply;
};

#define DRM_EVENT_FLIP_COMPLETE 0x02U
#define DRM_IOCTL_MODE_PAGE_FLIP 0xc01864b0U

struct drm_mode_crtc_page_flip {
	uint32_t crtc_id;
	uint32_t fb_id;
	uint32_t flags;
	uint32_t reserved;
	uint64_t user_data;
};

struct drm_event {
	uint32_t type;
	uint32_t length;
};

struct drm_event_vblank {
	struct drm_event base;
	uint64_t user_data;
	uint32_t tv_sec;
	uint32_t tv_usec;
	uint32_t sequence;
	uint32_t crtc_id;
};

#endif
