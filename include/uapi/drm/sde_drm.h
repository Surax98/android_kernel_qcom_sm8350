/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/*
 * msm-4.9/4.19 exported this as <drm/sde_drm.h>, where the SDM845 display HAL
 * (hardware/qcom-caf/sdm845) looks for it; the 5.4 display techpack
 * exports it as <display/drm/sde_drm.h>.
 */
#ifndef _UAPI_DRM_COMPAT_SDE_DRM_H
#define _UAPI_DRM_COMPAT_SDE_DRM_H

#ifdef __KERNEL__
/* include/uapi precedes the techpack's own dirs, so forward the techpack's <drm/sde_drm.h> */
#include <uapi/display/drm/sde_drm.h>
#else
#include <display/drm/sde_drm.h>
#endif

#endif
