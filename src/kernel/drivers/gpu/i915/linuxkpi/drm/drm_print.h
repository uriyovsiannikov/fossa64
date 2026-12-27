// SPDX-License-Identifier: BSD-2-Clause
/* KMS verbose logging is disabled in this build. */
#define DRM_DEBUG_KMS(...) do { if (0) os_drm_debug(__VA_ARGS__); } while (0)
void os_drm_debug(const char *format, ...);
