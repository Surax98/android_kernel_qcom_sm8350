/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The subset of LG's msm-4.9 <soc/qcom/lge/board_lge.h> used by the touch
 * driver. The 5.4 port has no LG boot-mode support (androidboot.mode, LAF,
 * factory cable), so these report a normal boot.
 */
#ifndef __TOUCH_LGE_BOARD_H
#define __TOUCH_LGE_BOARD_H

#include <linux/types.h>

typedef enum {
	LGE_BOOT_MODE_NORMAL = 0,
	LGE_BOOT_MODE_CHARGER,
	LGE_BOOT_MODE_CHARGERLOGO,
} lge_boot_mode_t;

typedef enum {
	LGE_LAF_MODE_NORMAL = 0,
	LGE_LAF_MODE_LAF,
} lge_laf_mode_t;

/* shortcut: always "normal boot"; wire up androidboot.mode when off-mode charging is ported */
static inline lge_boot_mode_t lge_get_boot_mode(void) { return LGE_BOOT_MODE_NORMAL; }
static inline bool lge_get_factory_boot(void) { return false; }
static inline lge_laf_mode_t lge_get_laf_mode(void) { return LGE_LAF_MODE_NORMAL; }
static inline bool lge_check_recoveryboot(void) { return false; }

#endif
