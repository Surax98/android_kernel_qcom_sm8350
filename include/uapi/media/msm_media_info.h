/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/*
 * msm-4.9/4.19 exported this as <media/msm_media_info.h>, where the SDM845
 * display HAL looks for it; the 5.4 video techpack exports it as
 * <vidc/media/msm_media_info.h>. (Kernel code gets include/media/ first.)
 */
#ifndef _UAPI_MEDIA_COMPAT_MSM_MEDIA_INFO_H
#define _UAPI_MEDIA_COMPAT_MSM_MEDIA_INFO_H

#ifndef __KERNEL__
#include <vidc/media/msm_media_info.h>
#endif

#endif
