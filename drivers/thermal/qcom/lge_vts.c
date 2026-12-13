// SPDX-License-Identifier: GPL-2.0-only
/*
 * LGE VTS (virtual temperature sensor): weighted sum of board thermistor
 * zones, as msm-4.9 qti_virtual_sensor's "vts-virt-therm" entry did. Also
 * exposes it at /proc/lge_power/adc/vts in 0.1 C units, the path LG's
 * thermal-engine reads for its skin rules (4.9: a lge_power symlink to
 * monitor-thermal's vts_temp = zone temp / 100).
 *
 * temp = (sum(coef[i] * temp(sensor[i])) + offset) / denominator   [mC]
 */

#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/thermal.h>

#define VTS_MAX_SENSORS 4

struct lge_vts {
	const char		*names[VTS_MAX_SENSORS];
	struct thermal_zone_device *src[VTS_MAX_SENSORS];
	s32			coef[VTS_MAX_SENSORS];
	int			count;
	s32			offset;
	s32			denominator;
};

static int lge_vts_get_temp(void *data, int *temp)
{
	struct lge_vts *vts = data;
	s64 sum = vts->offset;
	int i, t, ret;

	for (i = 0; i < vts->count; i++) {
		ret = thermal_zone_get_temp(vts->src[i], &t);
		if (ret)
			return ret;
		sum += (s64)vts->coef[i] * t;
	}
	*temp = div_s64(sum, vts->denominator);

	return 0;
}

static const struct thermal_zone_of_device_ops lge_vts_ops = {
	.get_temp = lge_vts_get_temp,
};

static int lge_vts_proc_show(struct seq_file *m, void *v)
{
	int temp, ret;

	ret = lge_vts_get_temp(m->private, &temp);
	if (ret)
		return ret;
	seq_printf(m, "%d\n", temp / 100);

	return 0;
}

static int lge_vts_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, lge_vts_proc_show, PDE_DATA(inode));
}

static const struct file_operations lge_vts_proc_fops = {
	.open		= lge_vts_proc_open,
	.read		= seq_read,
	.llseek		= seq_lseek,
	.release	= single_release,
};

static int lge_vts_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node;
	struct thermal_zone_device *tzd;
	struct proc_dir_entry *root, *adc;
	struct lge_vts *vts;
	int i, ret;

	vts = devm_kzalloc(&pdev->dev, sizeof(*vts), GFP_KERNEL);
	if (!vts)
		return -ENOMEM;

	vts->count = of_property_read_string_array(np, "lge,sensors",
						   vts->names, VTS_MAX_SENSORS);
	if (vts->count <= 0)
		return -EINVAL;
	ret = of_property_read_u32_array(np, "lge,coefficients",
					 (u32 *)vts->coef, vts->count);
	if (ret)
		return ret;
	of_property_read_s32(np, "lge,offset", &vts->offset);
	if (of_property_read_s32(np, "lge,denominator", &vts->denominator) ||
	    !vts->denominator)
		return -EINVAL;

	/* resolved here: get_temp runs under the zone lock, the lookup takes thermal_list_lock */
	for (i = 0; i < vts->count; i++) {
		vts->src[i] = thermal_zone_get_zone_by_name(vts->names[i]);
		if (IS_ERR(vts->src[i]))
			return -EPROBE_DEFER;
	}

	tzd = devm_thermal_zone_of_sensor_register(&pdev->dev, 0, vts,
						   &lge_vts_ops);
	if (IS_ERR(tzd))
		return PTR_ERR(tzd);

	root = proc_mkdir("lge_power", NULL);
	adc = root ? proc_mkdir("adc", root) : NULL;
	if (!adc || !proc_create_data("vts", 0444, adc, &lge_vts_proc_fops, vts))
		return -ENOMEM;

	return 0;
}

static const struct of_device_id lge_vts_match[] = {
	{ .compatible = "lge,vts-sensor", },
	{}
};

static struct platform_driver lge_vts_driver = {
	.driver = {
		.name = "lge-vts",
		.of_match_table = lge_vts_match,
		.suppress_bind_attrs = true,
	},
	.probe = lge_vts_probe,
};
builtin_platform_driver(lge_vts_driver);
