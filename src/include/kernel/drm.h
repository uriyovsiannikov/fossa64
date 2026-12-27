#ifndef KERNEL_DRM_H
#define KERNEL_DRM_H

#include "kernel/fd.h"

struct shm_object;
bool drm_card_available(void);
int drm_card_open(struct vnode *, uint32_t, struct fd_object **);
bool drm_card_is_object(const struct fd_object *);
int drm_card_view(struct fd_object *, uint64_t, uint64_t, uint64_t,
    struct shm_object **);

#endif
