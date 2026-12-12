# SPDX-License-Identifier: GPL-2.0-only
# LG SDM845 msm-4.9 CamX camera driver (see drivers/, imported from LG lineage-22.2 kernel)
include $(srctree)/techpack/camera/msm_legacy/config/sdm845camera.conf

LINUXINCLUDE    += -include $(srctree)/techpack/camera/msm_legacy/config/sdm845cameraconf.h \
                   -I$(srctree)/techpack/camera/msm_legacy/include/uapi/camera \
                   -I$(srctree)/techpack/camera/msm_legacy/include

USERINCLUDE     += -I$(srctree)/techpack/camera/msm_legacy/include/uapi/camera

obj-y += drivers/
