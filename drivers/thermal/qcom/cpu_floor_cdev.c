// SPDX-License-Identifier: GPL-2.0-only
/*
 * CPU frequency floor cooling device for low-temperature (tracks-low) zones.
 * msm-4.9 put cold floors on the CPUs through its cpufreq cooling device's
 * set_min_state; 5.4's cpufreq cooling only caps. State 1 adds a FREQ_QOS_MIN
 * request of qcom,floor-freq (kHz) on the cpufreq policy of qcom,cpu.
 */

#include <linux/cpu.h>
#include <linux/cpufreq.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_qos.h>
#include <linux/thermal.h>

struct cpu_floor_cdev {
	struct thermal_cooling_device	*cdev;
	struct freq_qos_request		req;
	unsigned long			state;
	u32				floor;
};

static int cpu_floor_get_max_state(struct thermal_cooling_device *cdev,
				   unsigned long *state)
{
	*state = 1;
	return 0;
}

static int cpu_floor_get_cur_state(struct thermal_cooling_device *cdev,
				   unsigned long *state)
{
	struct cpu_floor_cdev *cf = cdev->devdata;

	*state = cf->state;
	return 0;
}

static int cpu_floor_set_cur_state(struct thermal_cooling_device *cdev,
				   unsigned long state)
{
	struct cpu_floor_cdev *cf = cdev->devdata;
	int ret;

	if (state > 1)
		return -EINVAL;
	if (state == cf->state)
		return 0;

	ret = freq_qos_update_request(&cf->req,
			state ? cf->floor : FREQ_QOS_MIN_DEFAULT_VALUE);
	if (ret < 0)
		return ret;
	cf->state = state;

	return 0;
}

static const struct thermal_cooling_device_ops cpu_floor_ops = {
	.get_max_state = cpu_floor_get_max_state,
	.get_cur_state = cpu_floor_get_cur_state,
	.set_cur_state = cpu_floor_set_cur_state,
};

static int cpu_floor_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node, *cpu_np;
	struct cpufreq_policy *policy;
	struct cpu_floor_cdev *cf;
	char name[THERMAL_NAME_LENGTH];
	int cpu, ret;

	cf = devm_kzalloc(&pdev->dev, sizeof(*cf), GFP_KERNEL);
	if (!cf)
		return -ENOMEM;

	if (of_property_read_u32(np, "qcom,floor-freq", &cf->floor))
		return -EINVAL;

	cpu_np = of_parse_phandle(np, "qcom,cpu", 0);
	if (!cpu_np)
		return -EINVAL;
	cpu = of_cpu_node_to_id(cpu_np);
	of_node_put(cpu_np);
	if (cpu < 0)
		return cpu;

	policy = cpufreq_cpu_get(cpu);
	if (!policy)
		return -EPROBE_DEFER;
	ret = freq_qos_add_request(&policy->constraints, &cf->req,
				   FREQ_QOS_MIN, FREQ_QOS_MIN_DEFAULT_VALUE);
	cpufreq_cpu_put(policy);
	if (ret < 0)
		return ret;

	snprintf(name, sizeof(name), "cpu%d-floor", cpu);
	cf->cdev = thermal_of_cooling_device_register(np, name, cf,
						      &cpu_floor_ops);
	if (IS_ERR(cf->cdev)) {
		freq_qos_remove_request(&cf->req);
		return PTR_ERR(cf->cdev);
	}

	return 0;
}

static const struct of_device_id cpu_floor_match[] = {
	{ .compatible = "qcom,cpu-floor-cdev", },
	{}
};

static struct platform_driver cpu_floor_driver = {
	.driver = {
		.name = "cpu-floor-cdev",
		.of_match_table = cpu_floor_match,
		.suppress_bind_attrs = true,
	},
	.probe = cpu_floor_probe,
};
builtin_platform_driver(cpu_floor_driver);
