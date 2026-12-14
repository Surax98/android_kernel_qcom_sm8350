// SPDX-License-Identifier: GPL-2.0-only
/*
 * /sys/devices/platform/lge-unified-nodes/thermald_{ibat,iusb,idc}: LG
 * thermal-engine charging-current mitigation, as msm-4.9 unified-nodes.c
 * did through the veneer voters. Here they vote directly on the SMB2
 * FCC / USB_ICL / DC_ICL votables.
 *
 * Write a limit in mA (0 blocks charging); anything else (e.g. -1) releases.
 *
 * thermald_vdc: wireless charging voltage cap in mV (9000 / 5000; <= 0
 * releases), forwarded to the "wireless" supply VOLTAGE_MAX as on 4.9.
 *
 * charging_enable: 0 stops battery charging while the system keeps running
 * from the charger (CHG_DISABLE vote, as 4.9's battery_charging_enabled);
 * used by the LineageOS health HAL charging control.
 */

#include <linux/kernel.h>
#include <linux/platform_device.h>
#include <linux/pmic-voter.h>
#include <linux/power_supply.h>
#include <linux/sysfs.h>

#define THERMALD_VOTER "LGE_THERMALD_VOTER"
#define CHG_ENABLE_VOTER "LGE_CHG_ENABLE_VOTER"

struct thermald_node {
	struct device_attribute attr;
	const char *votable;
	int limit_ma;			/* -1 = released */
};

static ssize_t thermald_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct thermald_node *n = container_of(attr, struct thermald_node, attr);

	return scnprintf(buf, PAGE_SIZE, "%d\n", n->limit_ma);
}

static ssize_t thermald_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t size)
{
	struct thermald_node *n = container_of(attr, struct thermald_node, attr);
	struct votable *v = find_votable(n->votable);
	long ma;
	int rc;

	if (!v)
		return -ENODEV;
	if (kstrtol(buf, 10, &ma) || ma < 0 || ma > INT_MAX / 1000)
		ma = -1;
	rc = vote(v, THERMALD_VOTER, ma >= 0, ma >= 0 ? ma * 1000 : 0);
	if (rc < 0)
		return rc;
	n->limit_ma = ma;

	return size;
}

#define THERMALD_NODE(_name, _votable) {				\
	.attr = __ATTR(_name, 0664, thermald_show, thermald_store),	\
	.votable = _votable,						\
	.limit_ma = -1,							\
}

static struct thermald_node thermald_nodes[] = {
	THERMALD_NODE(thermald_ibat, "FCC"),
	THERMALD_NODE(thermald_iusb, "USB_ICL"),
	THERMALD_NODE(thermald_idc, "DC_ICL"),
};

static bool charging_enabled = true;

static ssize_t charging_enable_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", charging_enabled);
}

static ssize_t charging_enable_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t size)
{
	struct votable *v = find_votable("CHG_DISABLE");
	bool enable;
	int rc;

	if (!v)
		return -ENODEV;
	rc = kstrtobool(buf, &enable);
	if (rc)
		return rc;
	rc = vote(v, CHG_ENABLE_VOTER, !enable, 0);
	if (rc < 0)
		return rc;
	charging_enabled = enable;

	return size;
}
static DEVICE_ATTR_RW(charging_enable);

static ssize_t thermald_vdc_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct power_supply *psy = power_supply_get_by_name("wireless");
	union power_supply_propval val = { 0 };

	if (psy) {
		power_supply_get_property(psy, POWER_SUPPLY_PROP_VOLTAGE_MAX, &val);
		power_supply_put(psy);
	}
	return scnprintf(buf, PAGE_SIZE, "%d\n", val.intval);
}

static ssize_t thermald_vdc_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t size)
{
	struct power_supply *psy = power_supply_get_by_name("wireless");
	union power_supply_propval val;
	int rc;

	if (!psy)
		return -ENODEV;
	rc = kstrtoint(buf, 10, &val.intval);
	if (!rc)
		rc = power_supply_set_property(psy, POWER_SUPPLY_PROP_VOLTAGE_MAX,
					       &val);
	power_supply_put(psy);
	return rc ? rc : size;
}
static DEVICE_ATTR_RW(thermald_vdc);

static struct attribute *thermald_attrs[] = {
	&dev_attr_charging_enable.attr,
	&dev_attr_thermald_vdc.attr,
	&thermald_nodes[0].attr.attr,
	&thermald_nodes[1].attr.attr,
	&thermald_nodes[2].attr.attr,
	NULL,
};
ATTRIBUTE_GROUPS(thermald);

static int __init lge_thermald_nodes_init(void)
{
	struct platform_device_info info = {
		.name = "lge-unified-nodes",
		.id = PLATFORM_DEVID_NONE,
	};
	struct platform_device *pdev = platform_device_register_full(&info);

	if (IS_ERR(pdev))
		return PTR_ERR(pdev);

	return sysfs_create_groups(&pdev->dev.kobj, thermald_groups);
}
late_initcall(lge_thermald_nodes_init);
