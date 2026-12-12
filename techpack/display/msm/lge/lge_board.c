// SPDX-License-Identifier: GPL-2.0-only
/*
 * The two <soc/qcom/lge/board_lge.h> queries the LG display layer makes.
 * LG's devices_lge.c (factory cable / MFTS detection) is not ported to 5.4.
 */
#include <linux/types.h>
#include <soc/qcom/lge/board_lge.h>

/* shortcut: always a normal (non-factory, non-MFTS) boot; port devices_lge.c if factory test modes are needed */
bool lge_get_factory_boot(void)
{
	return false;
}

int lge_get_mfts_mode(void)
{
	return 0;
}
