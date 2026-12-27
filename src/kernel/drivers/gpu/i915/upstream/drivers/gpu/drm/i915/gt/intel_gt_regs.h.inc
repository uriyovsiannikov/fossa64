/* SPDX-License-Identifier: MIT */
/*
 * Copyright © 2022 Intel Corporation
 */

#define FORCEWAKE_ACK_RENDER_GEN9		_MMIO(0xd84)

#define FORCEWAKE_ACK_GT_MTL			_MMIO(0xdfc)

#define GMD_ID_GRAPHICS				_MMIO(0xd8c)

#define GEN12_BCS0_AUX_INV			_MMIO(0x4248)

#define   AUX_INV				REG_BIT(0)

#define GEN6_GDRST				_MMIO(0x941c)
#define   GEN6_GRDOM_FULL			(1 << 0)

#define   GEN11_GRDOM_GUC			REG_BIT(3)

#define FORCEWAKE_GT_GEN9			_MMIO(0xa188)

#define FORCEWAKE_RENDER_GEN9			_MMIO(0xa278)

#define   FORCEWAKE_KERNEL			BIT(0)
