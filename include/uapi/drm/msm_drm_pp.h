/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/*
 * msm-4.9/4.19 exported this as <drm/msm_drm_pp.h>, where the SDM845 display HAL
 * (hardware/qcom-caf/sdm845) looks for it; the 5.4 display techpack
 * exports it as <display/drm/msm_drm_pp.h>.
 */
#ifndef _UAPI_DRM_COMPAT_MSM_DRM_PP_H
#define _UAPI_DRM_COMPAT_MSM_DRM_PP_H

#ifdef __KERNEL__
/* include/uapi precedes the techpack's own dirs, so forward the techpack's <drm/msm_drm_pp.h> */
#include <uapi/display/drm/msm_drm_pp.h>
#else
#include <display/drm/msm_drm_pp.h>
#endif

#endif
