#ifndef KERNEL_DRM_H
#define KERNEL_DRM_H

#include "kernel/fd.h"

#define DRM_PIPE_A 1U

typedef bool (*drm_copyout_fn)(uint64_t, const void *, size_t);
int drm_mode_query(struct fd_object *, uint64_t, void *, drm_copyout_fn);
struct shm_object;
struct drm_clip_rect;
uint32_t drm_framebuffer_id(struct fd_object *);
struct os_drm_cursor;
int drm_cursor(struct fd_object *, const struct os_drm_cursor *, const uint32_t *);
struct os_drm_compose;
int drm_compose(struct fd_object *, const struct os_drm_compose *);
int drm_dirty_framebuffer(struct fd_object *, uint32_t, const struct drm_clip_rect *, uint32_t);
void drm_vblank_signal(bool valid, uint32_t sequence, uint64_t ns);
bool drm_card_available(void);
int drm_card_open(struct vnode *, uint32_t, struct fd_object **);
bool drm_card_is_object(const struct fd_object *);
int drm_card_view(struct fd_object *, uint64_t, uint64_t, uint64_t,
    struct shm_object **);

#endif
