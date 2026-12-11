#
# Makefile for the vl53L0 laser AF driver (LG judyln, CCI attached).
#
CAMDRV := $(srctree)/techpack/camera/msm_legacy/drivers

ccflags-y	+= -I$(CAMDRV)/vl53L0/inc -I$(CAMDRV)/vl53L0 -DCAMERA_CCI
ccflags-y	+= -I$(CAMDRV)/cam_utils
ccflags-y	+= -I$(CAMDRV)/cam_cpas/include
ccflags-y	+= -I$(CAMDRV)/cam_sensor_module/cam_sensor_io
ccflags-y	+= -I$(CAMDRV)/cam_sensor_module/cam_res_mgr
ccflags-y	+= -I$(CAMDRV)/cam_sensor_module/cam_sensor_utils
ccflags-y	+= -I$(CAMDRV)/cam_req_mgr
ccflags-y	+= -I$(CAMDRV)/cam_sensor_module/cam_cci
ccflags-y	+= -I$(CAMDRV)/cam_smmu/

obj-y			+= stmvl53l0.o
stmvl53l0-objs		:= stmvl53l0_module.o stmvl53l0_module-i2c.o stmvl53l0_module-cci.o src/vl53l0_api_calibration.o src/vl53l0_api_core.o src/vl53l0_api_histogram.o src/vl53l0_api_ranging.o src/vl53l0_api_strings.o src/vl53l0_api.o src/vl53l0_platform.o src/vl53l0_i2c_platform.o src/vl53l0_port_i2c.o src/vl53l010_api.o src/vl53l010_tuning.o
