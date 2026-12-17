// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2017-2018, The Linux Foundation. All rights reserved.
 *
 * AOP rail voltage floor cooling device (cx/mx/ebi), ported from msm-4.9 for
 * SDM845. 4.9 drove it through set_min_state (floor-type governor); 5.4 has no
 * min-state ops, so state 1 = floor on, 0 = floor off, like the other 5.4
 * floor devices (regulator_cdev, qmi cpuv_restriction_cold).
 */

#include <linux/err.h>
#include <linux/mailbox_client.h>
#include <linux/mailbox/qmp.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/thermal.h>

#define REG_MSG_FORMAT "{class:volt_flr, event:zero_temp, res:%s, value:%s}"
#define REG_CDEV_MAX_STATE 1
#define MBOX_TOUT_MS 1000
#define REG_MSG_MAX_LEN 100

struct reg_aop_cdev {
	struct thermal_cooling_device	*cdev;
	unsigned long			cur_state;
	const char			*resource_name;
	struct mbox_chan		*qmp_chan;
	struct mbox_client		client;
	struct mutex			lock;
};

static const char * const regulator_rail[] = { "cx", "mx", "ebi" };

static int aop_send_msg(struct reg_aop_cdev *reg_dev, bool floor)
{
	char msg_buf[REG_MSG_MAX_LEN] = {0};
	struct qmp_pkt pkt;
	int ret;

	ret = snprintf(msg_buf, REG_MSG_MAX_LEN, REG_MSG_FORMAT,
		       reg_dev->resource_name, floor ? "on" : "off");
	if (ret >= REG_MSG_MAX_LEN)
		return -E2BIG;

	pkt.size = REG_MSG_MAX_LEN;
	pkt.data = msg_buf;
	ret = mbox_send_message(reg_dev->qmp_chan, &pkt);

	return ret < 0 ? ret : 0;
}

static int reg_get_max_state(struct thermal_cooling_device *cdev,
			     unsigned long *state)
{
	*state = REG_CDEV_MAX_STATE;
	return 0;
}

static int reg_get_cur_state(struct thermal_cooling_device *cdev,
			     unsigned long *state)
{
	struct reg_aop_cdev *reg_dev = cdev->devdata;

	*state = reg_dev->cur_state;
	return 0;
}

static int reg_set_cur_state(struct thermal_cooling_device *cdev,
			     unsigned long state)
{
	struct reg_aop_cdev *reg_dev = cdev->devdata;
	int ret = 0;

	if (state > REG_CDEV_MAX_STATE)
		return -EINVAL;

	mutex_lock(&reg_dev->lock);
	if (reg_dev->cur_state != state) {
		ret = aop_send_msg(reg_dev, state);
		if (ret)
			pr_err("%s: floor %lu error:%d\n",
			       reg_dev->resource_name, state, ret);
		else
			reg_dev->cur_state = state;
	}
	mutex_unlock(&reg_dev->lock);

	return ret;
}

static const struct thermal_cooling_device_ops reg_dev_ops = {
	.get_max_state = reg_get_max_state,
	.get_cur_state = reg_get_cur_state,
	.set_cur_state = reg_set_cur_state,
};

static int reg_dev_probe(struct platform_device *pdev)
{
	struct reg_aop_cdev *reg_dev;
	int ret, idx;

	reg_dev = devm_kzalloc(&pdev->dev, sizeof(*reg_dev), GFP_KERNEL);
	if (!reg_dev)
		return -ENOMEM;
	mutex_init(&reg_dev->lock);

	ret = of_property_read_string(pdev->dev.of_node,
				      "qcom,reg-resource-name",
				      &reg_dev->resource_name);
	if (ret)
		return ret;

	for (idx = 0; idx < ARRAY_SIZE(regulator_rail); idx++)
		if (!strcmp(reg_dev->resource_name, regulator_rail[idx]))
			break;
	if (idx == ARRAY_SIZE(regulator_rail)) {
		dev_err(&pdev->dev, "Invalid resource:%s\n",
			reg_dev->resource_name);
		return -EINVAL;
	}

	reg_dev->client.dev = &pdev->dev;
	reg_dev->client.tx_block = true;
	reg_dev->client.tx_tout = MBOX_TOUT_MS;
	reg_dev->client.knows_txdone = false;
	reg_dev->qmp_chan = mbox_request_channel(&reg_dev->client, 0);
	if (IS_ERR(reg_dev->qmp_chan)) {
		ret = PTR_ERR(reg_dev->qmp_chan);
		if (ret != -EPROBE_DEFER)
			dev_err(&pdev->dev, "mbox request failed:%d\n", ret);
		return ret;
	}

	/*
	 * cur_state starts at 0 (floor off) but AOP was never told. LG 4.9 assumes AOP
	 * boots with the floor on and sends "off" on its first warm thermal update.
	 */
	ret = aop_send_msg(reg_dev, false);
	if (ret)
		dev_err(&pdev->dev, "%s: floor off error:%d\n",
			reg_dev->resource_name, ret);

	reg_dev->cdev = thermal_of_cooling_device_register(pdev->dev.of_node,
				(char *)reg_dev->resource_name,
				reg_dev, &reg_dev_ops);
	if (IS_ERR(reg_dev->cdev)) {
		mbox_free_channel(reg_dev->qmp_chan);
		return PTR_ERR(reg_dev->cdev);
	}

	return 0;
}

static const struct of_device_id reg_dev_of_match[] = {
	{ .compatible = "qcom,rpmh-reg-cdev", },
	{}
};

static struct platform_driver reg_dev_driver = {
	.driver = {
		.name = "reg-aop-cooling-device",
		.of_match_table = reg_dev_of_match,
		.suppress_bind_attrs = true,
	},
	.probe = reg_dev_probe,
};
builtin_platform_driver(reg_dev_driver);
