// SPDX-License-Identifier: GPL-2.0-only
/*
 * 5.4: the camera drivers register at late_initcall_sync, after the deferred
 * probe flush, so their providers (apps SMMU, GDSCs, interconnects) are up.
 * The request manager creates the subdev nodes only once every camera subdev
 * has registered, so this object is linked after all camera drivers; CCI then
 * installs its fops on its (now existing) node.
 */
#include <linux/module.h>

int cam_req_mgr_late_init(void);
int cam_cci_late_init(void);

static int __init cam_late_init(void)
{
	int rc = cam_req_mgr_late_init();

	return rc ? rc : cam_cci_late_init();
}
late_initcall_sync(cam_late_init);
