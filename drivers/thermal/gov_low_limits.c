// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2012, Intel Corporation.
 * Copyright (c) 2016-2017, The Linux Foundation. All rights reserved.
 *
 * low_limits_floor: for "tracks-low" zones. A trip is violated when the
 * temperature is AT OR BELOW it and clears once the temperature rises above
 * trip + hysteresis. While violated the bound cooling devices are set to
 * their upper state (a voltage/frequency floor). Ported from msm-4.9.
 */

#include <linux/thermal.h>

#include "thermal_core.h"

static void thermal_zone_trip_update(struct thermal_zone_device *tz, int trip)
{
	int trip_temp, trip_hyst = 0;
	struct thermal_instance *instance;
	bool throttle;
	int old_target;

	tz->ops->get_trip_temp(tz, trip, &trip_temp);
	if (tz->ops->get_trip_hyst)
		tz->ops->get_trip_hyst(tz, trip, &trip_hyst);
	trip_hyst += trip_temp;

	mutex_lock(&tz->lock);

	list_for_each_entry(instance, &tz->thermal_instances, tz_node) {
		if (instance->trip != trip)
			continue;

		throttle = tz->temperature <= trip_temp ||
			   (instance->target != THERMAL_NO_TARGET &&
			    tz->temperature < trip_hyst);

		old_target = instance->target;
		instance->target = throttle ? instance->upper
					    : THERMAL_NO_TARGET;

		if (instance->initialized && old_target == instance->target)
			continue;

		if (old_target == THERMAL_NO_TARGET &&
		    instance->target != THERMAL_NO_TARGET) {
			tz->passive += 1;
		} else if (instance->initialized &&
			   old_target != THERMAL_NO_TARGET &&
			   instance->target == THERMAL_NO_TARGET) {
			tz->passive -= 1;
		}

		instance->initialized = true;
		mutex_lock(&instance->cdev->lock);
		instance->cdev->updated = false; /* cdev needs update */
		mutex_unlock(&instance->cdev->lock);
	}

	mutex_unlock(&tz->lock);
}

static int low_limits_throttle(struct thermal_zone_device *tz, int trip)
{
	struct thermal_instance *instance;

	thermal_zone_trip_update(tz, trip);

	mutex_lock(&tz->lock);
	list_for_each_entry(instance, &tz->thermal_instances, tz_node)
		thermal_cdev_update(instance->cdev);
	mutex_unlock(&tz->lock);

	return 0;
}

static struct thermal_governor thermal_gov_low_limits_floor = {
	.name		= "low_limits_floor",
	.throttle	= low_limits_throttle,
};
THERMAL_GOVERNOR_DECLARE(thermal_gov_low_limits_floor);

/* msm-4.9 used the same logic for caps; 5.4 cdevs apply both via set_cur_state */
static struct thermal_governor thermal_gov_low_limits_cap = {
	.name		= "low_limits_cap",
	.throttle	= low_limits_throttle,
};
THERMAL_GOVERNOR_DECLARE(thermal_gov_low_limits_cap);
