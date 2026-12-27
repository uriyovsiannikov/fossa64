// SPDX-License-Identifier: BSD-2-Clause
#ifndef OS_DRM_DP_HELPER_H
#define OS_DRM_DP_HELPER_H
#include <drm/display/drm_dp.h>

bool drm_dp_channel_eq_ok(const u8 status[DP_LINK_STATUS_SIZE], int lanes);
bool drm_dp_clock_recovery_ok(const u8 status[DP_LINK_STATUS_SIZE], int lanes);
int drm_dp_bw_code_to_link_rate(u8 link_bw);
#endif
